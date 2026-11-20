# MafiaHub/Framework dependency pin.
#
# AvatarMP links a prebuilt Framework SDK (cmake/FrameworkBootstrap.cmake), so "which Framework" is part of
# the product, not an environment detail. This file is that record: the release whose archives are
# downloaded at configure time, and the SHA-256 of each archive AvatarMP consumes. A tag is a mutable ref,
# so the version alone would pin nothing; the hashes are what fix the content, and
# file(DOWNLOAD EXPECTED_HASH) fails the configure if an archive is ever repointed or tampered with.
#
# Plain set(), not CACHE entries: a cached value survives in an existing build tree, so bumping the
# pin here and reconfiguring incrementally would silently keep the old release.
#
# Raising this pin is a release-affecting change: rebuild and re-test the client and the server
# together before tagging. If the new Framework crosses a MAJOR boundary its network build token
# changes (NetworkPeer::BuildToken compares major components), so every peer must update together.
#
# The release notes of every Framework release carry this block ready to paste; or:
# shasum -a 256 Framework-<ver>-*. -DFW_SDK_ROOT or -DFW_SOURCE_DIR (see builds/build.bat) override it.
#
# Before the SDK AvatarMP built nested in the Framework tree, on whatever Framework commit was checked out.

# Framework 44.1.1 (from 40.0.0: replication interest by tick share, labels per player and on bones,
# the account proven in the connection request (44), C++23 (41.4)). Earlier: 38 moved the RPC identifier salt to runtime (InstanceOptions::rpcIdentifierSalt),
# 39 fixed the SDK package config on Linux, 40 ships the scripting-api tooling in the SDK.
set(FRAMEWORK_PIN_VERSION "44.1.1")

# One archive per OS; the Windows one carries the x86 and x64 libraries (AvatarMP uses x64 only).
set(FRAMEWORK_PIN_SHA256_windows "56ed287b3e54e0d83f2922ed3a2933cdf14986abe778de499dd68ef80b049a08")
set(FRAMEWORK_PIN_SHA256_linux "f0864de3b3d2497bfb1fc047fca3157fda9cfaad86f016b349a97770e2b81455")
