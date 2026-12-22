# Host Diagnostic Tool (`rc_inject`)

Standalone bench utility for sending private `cmd_set = 0x40` DUML frames to `dst_host = 0x0600` (`stick`, `keepalive`, `reflash`).

## Build (Android NDK aarch64)

```sh
aarch64-linux-android28-clang -O2 -fPIE -pie -I.. -o rc_inject rc_inject.c -ldl
```

## Usage (on device)

```sh
./rc_inject reflash 0x0600
./rc_inject keepalive 0x0600
./rc_inject stick 0x0600 --loop_hz 50
```
