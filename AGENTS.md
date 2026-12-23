# AGENTS.md - device/realme/realme_trinket_mainline

Agents must read this file before touching anything in this repository.

Part of the mainline repository set. Map of all repos: `vendor/mainline/docs/REPOSITORIES.md`.

Device tree for the realme 5 family (SM6125) on the Android common kernel.

## Read first

| Task | Read |
|------|------|
| Bootloader, rescue, known issues | `README.md` |
| Anything about bringup, kernel, boot, init, SELinux | `device/mainline/common/docs/README.md` |
| Anything Qualcomm | `device/mainline/qcom-common/docs/README.md` |
| Commits, style, review | `code-style`, `git-commit-style`, `general`, `user-preferences` skills |

## Modem NV data

The modem has no IMEI until the storage service serves
`/oppo/oem_partion`. `oppo_nv/` puts that file together at boot from
`oppodycnvbk`, `oppostanvbk` and `opporeserve1`, which are only ever
read. The entries in those partitions are per board; the kernel's
`oppo-project-info` node says which board this is. The modem reads the
file with a request for zero sectors.

The file and those partitions hold per-unit data. Keep them off commits,
logs and the host's shared folders.

## Hard rules

- Never write to the bootloader partitions, `modem`, `dsp`, `bluetooth`,
  `persist`, `modemst1`, `modemst2`, `fsg`, `fsc` or `vbmeta`. Never
  change the partition table.
- Boot images use header version 1 with the device tree appended to
  `Image.gz`. There is no bootconfig: `androidboot.*` goes in
  `BOARD_KERNEL_CMDLINE`. The bootloader passes on its first 511
  characters only and drops the rest without a message. Run
  `tools/check_bootimg.py` after every change to it.
- `boot` and `recovery` are 67108864 bytes each.
- The display block (`mdss`) has no reset in the kernel's board device
  tree: asserting it often resets the phone early in the boot.
- The bootloader needs `oppo,dtsi_no` in the device tree and the overlay,
  and refuses an overlay that uses no label. Run `tools/check_dt.py`
  after every device tree change.
- Run `tools/check_kconfig.sh <kernel source> <out dir>` after every
  change to the kernel config fragment.
- Do not add firmware or proprietary files. They go in
  `proprietary-files.txt` and reach the vendor tree with
  `extract-files.py`.
- Keep serial numbers and IMEIs out of commits and logs.
