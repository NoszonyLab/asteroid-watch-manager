# watch-bridge

The settings, files and packages of the watch for a computer, over SSH: the stream transport of [`docs/protocol.md`](../../docs/protocol.md).

| | Runs as | Does |
|---|---|---|
| `watch-bridge` | `watchman`, by sshd | passes packets between SSH and the two sockets |
| `watch-settings` | `ceres`, one per connection | the settings without SSH, see [`watch/settings`](../settings) |
| `watch-packaged` | root without capabilities | files and packages, see [`watch/packaged`](../packaged) |

## Rights

`watchman` has no password, no home it can write, and `watch-bridge` for a shell. sshd gives it `watch-bridge` whatever is asked for, with a key only: no shell, terminal,
forwarding, sftp or second session ([`data/sshd.conf`](data/sshd.conf)). Its sockets are in two directories:

| Socket | Owner, mode | For |
|---|---|---|
| `/run/watch-manager/settings` | `ceres:watchman` 0660, the group by the directory | the bridge, the user itself |
| `/run/watch-manager-files/socket` | `root:watchman` 0660 in a directory of 0750 | the bridge |

Both also look at who connects. `ceres` is not in the group and must not be: a program of the user could install packages.

A key for `watchman` is worth root, as a paired phone is: it installs packages, and their scripts do what they want.

## Install

After `watch-packaged` and `watch-settings`, as root: `opkg install watch-bridge_*.ipk`. The keys are where sshd has those of the other users:
with [meta-fresh](https://github.com/NoszonyLab/meta-fresh) in the settings, else in `/var/lib/watchman/.ssh/authorized_keys`, owned by root.

`opkg remove watch-bridge` takes the access away again: the user stays, and sshd refuses one whose shell is gone. Its keys are to be removed for themselves.

## Build and test

```sh
make
make check         # the bridge between a computer and services made in the test, with sanitizers
make check-system  # behind a real sshd, with the real services, in a throwaway container: tests/system.sh
```
