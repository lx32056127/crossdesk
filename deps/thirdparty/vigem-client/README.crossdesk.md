# ViGEmClient

Upstream: https://github.com/nefarius/ViGEmClient

Pinned revision: `b66d02d57e32cc8595369c53418b843e958649b4`. MIT-licensed client sources and headers; see LICENSE.

Built statically on Windows. The ViGEmBus kernel driver is installed separately by the user and is not bundled here. The upstream project is retired and is not actively maintained.

Local change: the X360 notification worker uses cancellable overlapped I/O and a joinable Windows thread handle. Unregister signals cancellation, drains pending I/O, and joins before freeing target/callback state. DS4 is not used by this integration.

The upstream Client.h comment encoding is normalized from Windows-1252 to UTF-8 for the project compiler settings.
