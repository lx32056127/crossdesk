# libvterm

Upstream: https://github.com/neovim/libvterm

Version 0.3.3, pinned commit `9d6d2112335080312ef8c36667fa717ded4f7daf`. MIT license; see LICENSE.

Used to interpret ConPTY VT output and encode keyboard input. OSC clipboard and host-side command callbacks are not enabled.

`src/encoding/DECdrawing.inc` and `uk.inc` are generated from the adjacent `.tbl`
files. Their lookup tables use explicit 128-element initializers so they compile
with MSVC C11 as well as GCC. The upstream C sources are otherwise unchanged.
The library and the C++ terminal wrapper compile with Visual Studio 2026 MSVC
14.50.35717; this is not a full Windows application build.
