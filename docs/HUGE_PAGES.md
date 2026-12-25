# Huge-page configuration

[Back to README](../README.md)

## Huge pages

The allocator works with ordinary Linux memory mappings and requests 2 MiB transparent huge pages (THP). Reserving 1 GiB HugeTLB pages is recommended on supported systems with enough RAM. 1 GiB huge pages require CPU `pdpe1gb` support (`grep -q pdpe1gb /proc/cpuinfo`).

For example, to reserve eight 1 GiB pages until reboot:

```bash
echo 8 | sudo tee /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages
```

Check the number reserved and free:

```bash
cat /sys/kernel/mm/hugepages/hugepages-1048576kB/{nr,free}_hugepages
```

If fragmentation prevents allocating enough pages at runtime, reserve them at boot by adding `hugepagesz=1G hugepages=8` to the kernel command line. Choose a reservation that fits your save and leaves RAM for the operating system and other applications. `FA_POOL_GB=-1` forces the THP fallback.

When using 1 GiB HugeTLB pages, disable Factorio's non-blocking saving (`non-blocking-saving=false` in `config/config.ini`, `"non_blocking_saving": false` in the server settings, or in-game via `Ctrl + Alt + Click` on **Settings → The rest**). The game forks for such a save. Every 1 GiB page that it changes during the save then needs a second free page, and without one the kernel ends the saving process. Certain Linux kernel versions can also lose the pages in the forked process. The allocator ends a process that lost them, so it cannot write a broken save. In both cases the game reports that the saving process crashed, and a headless server stops.

A large save can exceed the available HugeTLB reservation and continue in the THP portion of the pool. Run with `FA_STATS=1` and check `high-water` and `peak-live` when choosing the number of 1 GiB huge pages to reserve.