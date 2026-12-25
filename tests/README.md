# 主机侧测试

没有 i686 虚拟机时，这两个东西可以在普通 Linux 主机上验证 NovaFS。
`fs.c` 本身只依赖 `g_boot->ramdisk_addr` 和 `ata_write()`，所以把镜像映射进
内存再喂一个假的 `ata_write` 就能跑真实代码路径。

## 1. 功能测试（33 项）

```sh
# 造一个含已知文件的镜像（或用 make 生成的 build/novafs.img 的克隆）
mkdir -p /tmp/rt/rootfs/sub
printf 'hello novafs' > /tmp/rt/rootfs/hello.txt
printf 'nested\n'     > /tmp/rt/rootfs/sub/inner.txt
printf 'x'            > /tmp/rt/rootfs/tiny.txt
python3 mkfs.py /tmp/rt/rootfs /tmp/rt/novafs.img 256

gcc -std=gnu11 -O1 -I. -o /tmp/rt/fs_test fs.c tests/novafs_hosttest.c
/tmp/rt/fs_test /tmp/rt/novafs.img /tmp/rt/after.img
```

覆盖：挂载、根目录列举、按名查找、读、写、追加、截断、跨 3 块的 9000 字节文件、
mkdir/rmdir、rename、copy、delete、`fs_sync` 回写。

退出码 0 = 全部通过，非 0 = 失败项数。

注意两点，都是测试脚手架的性质、不是内核的问题：

- 测试把镜像 `mmap` 到 `0x40000000`（低于 4 GiB），因为真实内核拿到的是 32 位物理
  地址；若改成 `malloc` 的 64 位指针，再经 `boot_info.ramdisk_addr` 的 `u32`
  截断就会崩。
- `ata_write()` 写进一块模拟整盘（8 MiB）的缓冲，NovaFS 镜像在 LBA 1024，
  和 `stage2.asm` 的 `RAMDISK_LBA` 一致。

## 2. 镜像结构校验（不依赖 fs.c）

```sh
python3 tests/verify_image.py build/novafs.img        # 独立镜像
python3 tests/verify_image.py build/novaos.img 1024   # 整盘镜像，从 LBA 1024 起
```

解析超级块 → 遍历 inode → 读目录项 → 和块位图对账。用来确认 `fs_sync()`
写回去的镜像仍然自洽。
