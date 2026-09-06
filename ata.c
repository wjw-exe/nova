/* =====================================================================
 *  NovaOS -- ATA/IDE PIO driver (LBA28, used for persisting NovaFS)
 * ===================================================================== */
#include <novaos.h>

#define ATA_IO    0x1F0
#define ATA_CTRL  0x3F6
#define ATA_IO2   0x170
#define ATA_CTRL2 0x376

static int ata_io = ATA_IO;
static int ata_ctrl = ATA_CTRL;
static int ata_slave = 0;
static int ata_ok = 0;
static uint32_t ata_sectors = 0;
static char ata_model[41];

#define ATA_SR_BSY  0x80
#define ATA_SR_DRQ  0x08
#define ATA_SR_ERR  0x01
#define ATA_SR_DF   0x20

static void ata_delay(void)
{
    for (int i = 0; i < 5; i++) inb(ata_ctrl);
}

static int ata_wait_not_busy(uint32_t timeout)
{
    uint32_t t = 0;
    while ((inb(ata_io + 7) & ATA_SR_BSY) && t++ < timeout) io_wait();
    return !(inb(ata_io + 7) & ATA_SR_BSY);
}

static int ata_wait_drq(uint32_t timeout)
{
    uint32_t t = 0;
    uint8_t st;
    while (t++ < timeout) {
        st = inb(ata_io + 7);
        if (st & (ATA_SR_ERR | ATA_SR_DF)) return 0;
        if ((st & ATA_SR_DRQ) && !(st & ATA_SR_BSY)) return 1;
        io_wait();
    }
    return 0;
}

static int ata_identify_dev(int io, int ctrl, int slave, uint16_t *idbuf)
{
    outb(io + 6, (uint8_t)(slave ? 0xB0 : 0xA0));
    ata_delay();
    outb(ctrl, 0);
    outb(io + 2, 0);
    outb(io + 3, 0);
    outb(io + 4, 0);
    outb(io + 5, 0);
    outb(io + 7, 0xEC);
    ata_delay();

    if (inb(io + 7) == 0) return 0;             /* no drive                 */

    uint32_t t = 0;
    while ((inb(io + 7) & ATA_SR_BSY) && t++ < 100000) io_wait();
    if (inb(io + 7) & (ATA_SR_ERR | ATA_SR_DF)) return 0;
    if (!(inb(io + 7) & ATA_SR_DRQ)) {
        /* not a normal ATA device */
        uint8_t lba1 = inb(io + 3), lba2 = inb(io + 4);
        if (lba1 || lba2) return 0;
    }
    for (int i = 0; i < 256; i++)
        idbuf[i] = inw(io + 0);
    return 1;
}

int ata_init(void)
{
    uint16_t idbuf[256];
    static const int ios[2] = { ATA_IO, ATA_IO2 };
    static const int ctrls[2] = { ATA_CTRL, ATA_CTRL2 };

    ata_ok = 0;
    for (int bus = 0; bus < 2 && !ata_ok; bus++) {
        for (int sl = 0; sl < 2 && !ata_ok; sl++) {
            ata_io = ios[bus];
            ata_ctrl = ctrls[bus];
            ata_slave = sl;
            memset(idbuf, 0, sizeof(idbuf));
            if (!ata_identify_dev(ata_io, ata_ctrl, ata_slave, idbuf)) continue;
            if ((idbuf[0] & 0x8000)) continue;              /* ATAPI device  */

            ata_sectors = ((uint32_t)idbuf[61] << 16) | (uint32_t)idbuf[60];
            if (ata_sectors == 0) continue;
            for (int i = 0; i < 40; i += 2) {
                ata_model[i]     = (char)(idbuf[27 + i / 2] >> 8);
                ata_model[i + 1] = (char)(idbuf[27 + i / 2] & 0xFF);
            }
            ata_model[40] = 0;
            for (int i = 39; i >= 0 && ata_model[i] == ' '; i--) ata_model[i] = 0;
            ata_ok = 1;
        }
    }
    if (!ata_ok) {
        ata_io = ATA_IO; ata_ctrl = ATA_CTRL; ata_slave = 0;
        ata_sectors = 0;
    }
    return ata_ok;
}

int ata_present(void)          { return ata_ok; }
uint32_t ata_total_sectors(void) { return ata_sectors; }

void ata_identify(char *model, int max)
{
    if (!model || max <= 0) return;
    strncpy(model, ata_ok ? ata_model : "none", (size_t)max - 1);
    model[max - 1] = 0;
}

int ata_read(uint32_t lba, uint32_t sectors, void *buf)
{
    if (!ata_ok) return 0;
    uint16_t *p = buf;
    for (uint32_t s = 0; s < sectors; s++) {
        if (!ata_wait_not_busy(1000000)) return 0;
        outb(ata_io + 6, (uint8_t)((ata_slave ? 0xF0 : 0xE0) | ((lba >> 24) & 0x0F)));
        ata_delay();
        outb(ata_io + 2, 1);
        outb(ata_io + 3, (uint8_t)(lba & 0xFF));
        outb(ata_io + 4, (uint8_t)((lba >> 8) & 0xFF));
        outb(ata_io + 5, (uint8_t)((lba >> 16) & 0xFF));
        outb(ata_io + 7, 0x20);
        if (!ata_wait_drq(1000000)) return 0;
        for (int i = 0; i < 256; i++) p[i] = inw(ata_io + 0);
        p += 256;
        lba++;
        io_wait();
    }
    return 1;
}

int ata_write(uint32_t lba, uint32_t sectors, const void *buf)
{
    if (!ata_ok) return 0;
    const uint16_t *p = buf;
    for (uint32_t s = 0; s < sectors; s++) {
        if (!ata_wait_not_busy(1000000)) return 0;
        outb(ata_io + 6, (uint8_t)((ata_slave ? 0xF0 : 0xE0) | ((lba >> 24) & 0x0F)));
        ata_delay();
        outb(ata_io + 2, 1);
        outb(ata_io + 3, (uint8_t)(lba & 0xFF));
        outb(ata_io + 4, (uint8_t)((lba >> 8) & 0xFF));
        outb(ata_io + 5, (uint8_t)((lba >> 16) & 0xFF));
        outb(ata_io + 7, 0x30);
        if (!ata_wait_drq(1000000)) return 0;
        for (int i = 0; i < 256; i++) outw(ata_io + 0, p[i]);
        p += 256;
        lba++;
        /* flush cache */
        outb(ata_io + 7, 0xE7);
        ata_delay();
        if (!ata_wait_not_busy(1000000)) return 0;
    }
    return 1;
}
