# third_party

Other people's code, kept exactly as its authors published it, so that
updating it is replacing the directory. Whatever ThreadOS needs changed
lives elsewhere, as replacements built over a copy (`libc/overlay`), or
as code of our own around it (`apps/js`).

| Directory | What                                   | Version    | Licence | From |
|-----------|----------------------------------------|------------|---------|------|
| `musl/`   | musl, a C library                      | 1.2.5      | MIT (`COPYRIGHT`) | https://musl.libc.org/ |
| `quickjs/`| QuickJS, a JavaScript engine (core)    | 2026-06-04 | MIT (`LICENSE`)   | https://bellard.org/quickjs/ |
| `litehtml/` | litehtml, an HTML/CSS layout engine, with gumbo (an HTML5 parser) inside | git 8848b99 (2026-10-12); gumbo 0.14.1 | BSD-3-Clause (`LICENSE`); gumbo Apache-2.0 (`src/gumbo/LICENSE`) | https://github.com/litehtml/litehtml |
| `ffmpeg-9.0.tar.xz` | FFmpeg demuxers and audio/video decoders | 9.0 | LGPL-2.1-or-later (`COPYING.LGPLv2.1`) | https://ffmpeg.org/releases/ffmpeg-9.0.tar.xz |
| `zlib-1.4.tar.xz` | zlib, deflate compression | 1.4 | zlib (`LICENSE` in the archive) | https://zlib.net/zlib-1.4.tar.xz (SHA-256 `4f11c512053d7bab8d9e9b89bde3575add3e4c50a383b42ef6cb837035fc5a7c`, as zlib.net lists it; the GitHub release is the same file) |
| `curl-8.23.0.tar.xz` | curl and libcurl, a URL transfer library | 8.23.0 | curl (MIT-style, `COPYING` in the archive) | https://curl.se/download/curl-8.23.0.tar.xz (SHA-256 `8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5`; the GitHub release is the same file) |
| `mbedtls-3.6.7.tar.bz2` | Mbed TLS, TLS 1.2 and 1.3, X.509 and the cryptography under them | 3.6.7 (LTS) | Apache-2.0, taken under that one of its two licences (Apache-2.0 OR GPL-2.0-or-later, `LICENSE` in the archive) | https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.7/mbedtls-3.6.7.tar.bz2 (SHA-256 `a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6`, as the release page lists it) |
| `cacert/cacert.pem` | Mozilla's root certificates, as the CA bundle curl.se extracts from NSS's certdata.txt | Mozilla data of 2026-11-05 | MPL-2.0 (Mozilla's certdata.txt) | https://curl.se/ca/cacert.pem (SHA-256 `427c064216761a1e72a8b30f0d954d08cb6e4435a82091fb865afd20c8497285`, as curl.se publishes it in cacert.pem.sha256) |
| `freetype-2.15.0.tar.xz` | FreeType, a font engine | 2.15.0 | FreeType License (BSD-style, `LICENSE.TXT` and `docs/FTL.TXT` in the archive) | https://download.savannah.gnu.org/releases/freetype/freetype-2.15.0.tar.xz (SHA-256 `93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5`; the SourceForge copy is the same file) |
| `harfbuzz/` | HarfBuzz, a text shaping engine | 15.1.0 | Old MIT (`COPYING`) | https://github.com/harfbuzz/harfbuzz/releases/download/15.1.0/harfbuzz-15.1.0.tar.xz (SHA-256 `0fc7c565443a5f4be7da65ac5ee5bd737d9b158dc908708b7689a0a5796b0c8d`) |
| `sqlite-amalgamation-3540100.zip` | SQLite, an SQL database engine, and its command-line shell | 3.54.1 | Public domain (the header of `sqlite3.c`) | https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip (SHA3-256 `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30`, as sqlite.org lists it) |
| `acpica-unix-20260408.tar.gz` | ACPICA, the interpreter of the firmware's ACPI AML | 20260408 | BSD-3-Clause, taken under that one of its three licences (Intel's own, BSD-3-Clause or GPL-2.0, the header of every file) | https://mirrors.mit.edu/libreboot/misc/acpica/acpica-unix-20260408.tar.gz (Libreboot's mirror of Intel's release archives; SHA-256 `e66ceb26d6d514ce164fe22f5a4f7ca165cc38349d7a97f41a21f19b364647a2`, as the mirror's .sha256 lists it) |
| `webkit/wpewebkit-2.54.2.tar.xz` | WPE WebKit, the release of WebKit for embedded systems - the port with a platform layer of its own to put pages on a screen: so far its JavaScript engine, JavaScriptCore, with WTF under it | 2.54.2 | LGPL-2.1-or-later and BSD-2-Clause (each file's header; JavaScriptCore and WTF are mostly BSD) | https://wpewebkit.org/releases/wpewebkit-2.54.2.tar.xz (SHA-256 `f3284e19e47fcb5ac8c63c2e1c113dbd65b2423eb8a545f5b345707829004f56`, as the release's .sums lists it) |
| `icu/icu4c-78.3-sources.tgz` | ICU, Unicode and locale data and algorithms, for WebKit | 78.3 | Unicode-3.0 (`LICENSE` in the archive) | https://github.com/unicode-org/icu/releases/download/release-78.3/icu4c-78.3-sources.tgz (SHA-512 `04a49455e1489030c520a4bfd2664fa2171e7938d08f2acdbbcb1fda976639fd8b1f0704f2eec89ba59a7b6d118ceaab6ec5a096e40d9085a0895d91ce225245`, as the release's SHASUM512.txt lists it) |
| `glib-2.90.1.tar.xz` | GLib, GObject and GIO: the main loop, threads, objects and signals, data structures, streams - what WebKit's processes are built on | 2.90.1 | LGPL-2.1-or-later (`COPYING` in the archive) | https://download.gnome.org/sources/glib/2.90/glib-2.90.1.tar.xz (SHA-256 `93c941aa17d5eb1d53fe838365f29a8b4e539c222a256d974ec8f30fc413e396`, as GNOME's glib-2.90.1.sha256sum lists it) |
| `libffi-3.5.2.tar.gz` | libffi, calls to C functions described at run time, for GObject's signals | 3.5.2 | MIT (`LICENSE` in the archive) | https://github.com/libffi/libffi/releases/download/v3.5.2/libffi-3.5.2.tar.gz (SHA-256 `f3a3082a23b37c293a4fcd1053147b371f2ff91fa7ea1b2a52e335676bac82dc`, computed on download; the release lists none) |
| `pcre2-10.48.tar.bz2` | PCRE2, regular expressions, for GLib's GRegex | 10.48 | BSD-3-Clause with the PCRE2 exception (`LICENCE.md` in the archive) | https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.48/pcre2-10.48.tar.bz2 (SHA-256 `b6c68fdf6f3ac31388b50aa89ff0fc49c00c987c16e7b5146491d12003f2c8ed`, computed on download; the release signs it with a GPG key instead) |
| `libpng-1.6.59.tar.xz` | libpng, the PNG reference library, for web pages' pictures | 1.6.59 | libpng License v2 (`LICENSE` in the archive) | https://download.sourceforge.net/libpng/libpng-1.6.59.tar.xz (SHA-256 `d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389`, computed on download; the release signs it instead) |
| `libjpeg-turbo-3.2.1.tar.gz` | libjpeg-turbo, JPEG coding, for web pages' pictures, the Gallery and the Camera | 3.2.1 | IJG, BSD-3-Clause and zlib (`LICENSE.md`, `README.ijg` in the archive) | https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.1/libjpeg-turbo-3.2.1.tar.gz (SHA-256 `c27ad72a68da151177929aa969ae773a2da5ac2af9ce946079314fdac8cece7f`, computed on download; the release signs it instead) |
| `libxml2-2.15.4.tar.xz` | libxml2, an XML parser, for XHTML, SVG and XML documents and fontconfig's configuration | 2.15.4 | MIT (`Copyright` in the archive) | https://download.gnome.org/sources/libxml2/2.15/libxml2-2.15.4.tar.xz (SHA-256 `98087fd181d9070724f3fbc65c7377db03038eb92bd882374daff44940138821`, as GNOME's libxml2-2.15.4.sha256sum lists it) |
| `fontconfig-2.18.3.tar.xz` | fontconfig, which font for a family a page names | 2.18.3 | MIT-style (`COPYING` in the archive) | https://gitlab.freedesktop.org/api/v4/projects/890/packages/generic/fontconfig/2.18.3/fontconfig-2.18.3.tar.xz (SHA-256 `4f7b554a38cdf78c033f666c8871f3749e14a094f65a07f630c91ed0b43d35e3`, as the release's .sha256sum lists it) |
| `openssl-3.5.9.tar.gz` | OpenSSL, TLS and the cryptography under it, for glib-networking | 3.5.9 (LTS) | Apache-2.0 (`LICENSE.txt` in the archive) | https://github.com/openssl/openssl/releases/download/openssl-3.5.9/openssl-3.5.9.tar.gz (SHA-256 `603f5602e2eef00d77fbd429d34dcd5822bb301757a1bc9cdb24c670f1eb859a`, as the release's .sha256 lists it) |
| `nghttp2-1.70.0.tar.xz` | nghttp2, HTTP/2 framing and header compression, for libsoup | 1.70.0 | MIT (`COPYING` in the archive) | https://github.com/nghttp2/nghttp2/releases/download/v1.70.0/nghttp2-1.70.0.tar.xz (SHA-256 `e05cb1388eaca3830aded4ccf20044b6e1ac1a61411dcca11b0437c4285c8bc2`, computed on download; the release signs it instead) |
| `libpsl-0.23.1.tar.gz` | libpsl, the public suffix list: which domains a cookie may be set for | 0.23.1 | MIT (`COPYING` in the archive); the list itself MPL-2.0 (the header of `list/public_suffix_list.dat`) | https://github.com/rockdaboot/libpsl/releases/download/0.23.1/libpsl-0.23.1.tar.gz (SHA-256 `8fbb03054556498ba9c4cc48fcaa36a4483748c6504a65bdb9ba348f555b0e56`, computed on download; the release signs it instead) |
| `libsoup-3.8.1.tar.xz` | libsoup, an HTTP client library: HTTP/1.1 and HTTP/2, cookies, redirects, content decoding - the web engine's network process | 3.8.1 | LGPL-2.0-or-later (`COPYING` in the archive) | https://download.gnome.org/sources/libsoup/3.8/libsoup-3.8.1.tar.xz (SHA-256 `5013dcef9136f6f861e6529fca578af50c1f52a39219027fb5aff652d1371a04`, as GNOME's libsoup-3.8.1.sha256sum lists it) |
| `glib-networking-2.90.1.tar.xz` | glib-networking, TLS for GIO (through OpenSSL) and proxies from the environment | 2.90.1 | LGPL-2.1-or-later with an exception for linking OpenSSL (`COPYING` and `LICENSE_EXCEPTION` in the archive) | https://download.gnome.org/sources/glib-networking/2.90/glib-networking-2.90.1.tar.xz (SHA-256 `ea95636590098355a05e3027579dba1a9a950b05e456b2488ea03d82e4b6c18a`, as GNOME's glib-networking-2.90.1.sha256sum lists it) |
| `libwebp-1.6.0.tar.gz` | libwebp, WebP pictures: the decoder, the demuxer and animation, and the encoder WebKit does not use but the library carries | 1.6.0 | BSD-3-Clause (`COPYING`, with Google's patent grant in `PATENTS`) | https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz (SHA-256 `e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564`, computed on download) |
| `libtasn1-4.21.0.tar.gz` | libtasn1, ASN.1 and DER: the keys Web Crypto imports and exports | 4.21.0 | LGPL-2.1-or-later for the library (`COPYING.LESSERv2`; its tools, GPL-3.0, are not built) | https://ftp.gnu.org/gnu/libtasn1/libtasn1-4.21.0.tar.gz (SHA-256 `1d8a444a223cc5464240777346e125de51d8e6abf0b8bac742ac84609167dc87`, computed on download) |
| `libgpg-error-1.61.tar.bz2` | libgpg-error, the error codes and the small runtime under libgcrypt | 1.61 | LGPL-2.1-or-later (`COPYING.LIB`) | https://gnupg.org/ftp/gcrypt/libgpg-error/libgpg-error-1.61.tar.bz2 (SHA-256 `7a85413f2bc354f4f8aa832b718af122e48965e9e0eb9012ee659c13c6385c93`, computed on download) |
| `libgcrypt-1.12.4.tar.bz2` | libgcrypt, the algorithms of Web Crypto: digests, HMAC, AES, PBKDF2 and HKDF, RSA, ECDSA, ECDH, X25519, Ed25519 | 1.12.4 | LGPL-2.1-or-later (`COPYING.LIB`; `LICENSES` lists what parts came under) | https://gnupg.org/ftp/gcrypt/libgcrypt/libgcrypt-1.12.4.tar.bz2 (SHA-256 `d77f68f48879510e79a2f65977ccc68981781ea0923e5bdffac2a193ea3d660e`, computed on download) |
| `libepoxy-1.5.10.tar.xz` | libepoxy, OpenGL and EGL entry points looked up at run time | 1.5.10 | MIT (`COPYING`) | https://download.gnome.org/sources/libepoxy/1.5/libepoxy-1.5.10.tar.xz (SHA-256 `072cda4b59dd098bba8c2363a6247299db1fa89411dc221c8b81b8ee8192e623`, as GNOME's libepoxy-1.5.10.sha256sum lists it) |
| `libxkbcommon-1.13.1.tar.gz` | libxkbcommon, keymaps: keys to keysyms and text, the way WPE's platform layer speaks of a keyboard | 1.13.1 | MIT-style (`LICENSE`) | http://deb.debian.org/debian/pool/main/libx/libxkbcommon/libxkbcommon_1.13.1.orig.tar.gz - Debian's copy of the archive of upstream's tag xkbcommon-1.13.1 (commit 920ea79); upstream publishes no tarball of its own (SHA-256 `6802621c81b674e468d2346a8f6d9a48ba5c154b72434a1c9e1a3eaa29f36fb5`, as Debian's libxkbcommon_1.13.1-1.dsc lists it) |
| `khronos/` | The Khronos Group's EGL headers (`EGL/egl.h`, `eglext.h`, `eglplatform.h`, `KHR/khrplatform.h`), which libepoxy builds against | EGL-Registry commit 00de6df1cc738a7a9e138680273363cde5345123 | Apache-2.0 for the EGL headers (their SPDX lines); `khrplatform.h` under its own MIT-style terms (in the file) | https://github.com/KhronosGroup/EGL-Registry, `api/` at that commit (SHA-256 `a7c24c828bf2e1a4dfe6511b4f4812b948a285eb54787074015896976d4da076` egl.h, `210064270c19924a15452287a005d59a8af8b4414d22957c04b80649c1466d33` eglext.h, `25b5391655effcf363a38fa00c3154f356a3eab3d35dc067847875513cf1e441` eglplatform.h, `7b1e01aaa7ad8f6fc34b5c7bdf79ebf5189bb09e2c4d2e79fc5d350623d11e83` khrplatform.h) |
| `iwlwifi/` | Firmware for the Intel Wireless 3160 Wi-Fi card (`iwlwifi-3160-17.ucode`), a binary the card runs itself | 17.bfb58538.0 | Intel's firmware licence: redistribution in binary form only, unmodified (`LICENCE.iwlwifi_firmware`) | https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git (`intel/iwlwifi/`) |
| `gstreamer/` | GStreamer, the media framework WebKit plays pages' video and audio with: the core (`gstreamer-1.28.9.tar.xz`), gst-plugins-base, -good and -bad, and gst-libav (FFmpeg's decoders as GStreamer elements) | 1.28.9 | LGPL-2.1-or-later (`COPYING` in each archive; -bad's few GPL plugins are not built, `-Dgpl=disabled`) | https://gstreamer.freedesktop.org/src/ (SHA-256 as each archive's .sha256sum lists it: core `6dbf744f583131a34845cc641e803843766a9ba80ce00378a9043fd6d8d5fb38`, base `c1fda668b520e6aef763c0eb962c032c9fe52bce322e8b00c69b4e9e847bddc1`, good `e518cd97483706a252e95e60312a22d23dec6f5e7673af6f5bde719c3a9ca7f4`, bad `4a4e0b7bf84f868378c48f143a7ac3a98923b488a5b74f1a35ba46bc3c43f6b1`, libav `4b3df21fa70972a80891d2298cf32c14a62c3db4483d545c7ac018230399186b`) |
| `opus/` | libopus, Opus's reference library: GStreamer's `opusparse` frames Opus packets with it (Media Source Extensions take Opus only through that parser); the decoding is FFmpeg's | 1.5.2 | BSD-3-Clause (`COPYING`) | https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz (SHA-256 `65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1`, as xiph.org's SHA256SUMS.txt lists it); built without its programs, tests, documentation and ARM assembly, and without the neural features 1.5 adds (off by default: deep PLC, DRED, OSCE) |
| `brotli-rfc7932/` | Brotli's fixed data - the static dictionary, the word transforms and the context tables of RFC 7932 - for ThreadOS's own WOFF2 decoder (`user/ubrotli.h`) | libbrotlicommon 1.1.0 | MIT (`README.md`) | Debian's libbrotli1 1.1.0, dumped unchanged (the static dictionary's SHA-256 in `README.md`) |
| `llvm/` | The LLVM project: clang, a C and C++ compiler, lld, a linker, the binary tools beside them (`llvm-ar`, `nm`, `objdump`, `objcopy`, `size`, `readelf`) and compiler-rt's builtins - a compiler that runs on ThreadOS (`llvm-project-23.1.6.src.tar.xz`, in four parts `.0` to `.3`) | 23.1.6 | Apache-2.0 with LLVM Exceptions (`llvm/LICENSE.TXT`; the regular expressions in `llvm/lib/Support/` BSD-style, `COPYRIGHT.regex`; BLAKE3 CC0-1.0 or Apache-2.0, `llvm/lib/Support/BLAKE3/LICENSE`) | https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.6/llvm-project-23.1.6.src.tar.xz (SHA-256 `d3b86ab29cfb4445a6652e5c2642ccc75e04e38084dde3701d323320f35a31da` of the whole, computed on download; its signature, `llvm-project-23.1.6.src.tar.xz.sig` on the release page, checked against LLVM's release keys, https://releases.llvm.org/release-keys.asc: a good signature by Tobias Hieta, key `D574BD5D1D0E98895E3BF90044F2485E45D59042`) |
| `mesa/` | Mesa, the OpenGL implementation: the GL state tracker, the GLSL and NIR shader compilers, and gallium's software drivers - llvmpipe, which compiles shaders to machine code with LLVM, and softpipe - with OpenGL up to 4.6 core (`mesa-26.3.2.tar.xz`, in two parts `.0` and `.1`) | 26.3.2 | MIT for the core (`docs/license.rst`, `licenses/MIT`); each file's SPDX tag for the rest - of what is built, BLAKE3 Apache-2.0 (`licenses/Apache-2.0`), the C11 threads BSL-1.0 (`licenses/BSL-1.0`), Berkeley SoftFloat BSD-3-Clause (`src/util/softfloat.c`). The GPL files in the tree belong to drivers ThreadOS does not build | https://archive.mesa3d.org/mesa-26.3.2.tar.xz (SHA-256 `a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d` of the whole, computed on download; its signature, `mesa-26.3.2.tar.xz.sig` beside it, checked against the keys in Mesa's `docs/release-maintainers-keys.asc`: a good signature by Dylan Baker, key `71C4B75620BC75708B4BDB254C95FAAB3EB073EC`) |
| `python/` | CPython, the Python language's interpreter and its standard library (`Python-3.15.3.tar.xz`), with what it carries inside: libmpdec (`decimal`), expat (XML), mimalloc and the HACL* digests | 3.15.3 | PSF-2.0 (`LICENSE`; `Doc/license.rst` repeats it and adds the notices of the software inside - libmpdec BSD-2-Clause, expat MIT, mimalloc MIT and others; HACL* MIT, the header of each `Modules/_hacl/` file) | https://www.python.org/ftp/python/3.15.3/Python-3.15.3.tar.xz (SHA-256 `56662f9aa410e0477977b21dcda5f81884e5e0083c915e7259d2f4ccde4fb1a8`, computed on download; its Sigstore bundle, `Python-3.15.3.tar.xz.sigstore` beside it, verified with `sigstore verify identity` as signed by hugo@python.org through https://github.com/login/oauth - the release manager and issuer python.org lists for 3.15) |
| `openjdk/` | OpenJDK, Java SE's reference implementation: the HotSpot virtual machine (its interpreter and both JITs), the class library and the tools (`javac`, `jar`, `jshell`), with the native libraries it carries inside - zlib, libjpeg, giflib, libpng, Little CMS and HarfBuzz for the headless `java.desktop` (`openjdk-25.0.5.1-ga-notest.tar.xz`); its FreeType is the one in `freetype-2.15.0.tar.xz` | 25.0.5.1 (jdk25u, tag `jdk-25.0.5.1-ga`) | GPL-2.0 with the Classpath Exception (`LICENSE`), so a program it runs or links keeps its own licence; `ASSEMBLY_EXCEPTION` and `ADDITIONAL_LICENSE_INFO` beside it, and each module's `legal/` the notices of the libraries inside (zlib, libpng and the rest under their own licences) | https://github.com/openjdk/jdk25u, tag `jdk-25.0.5.1-ga` (commit `d748fac9683a445a8d76c40f132a83604df82efb`), packed with `git archive`; SHA-256 of the archive `06a8bd7f6edcd0dea607bd928c75c90205606f17254be2dbeb71d3f0a5baac76` |
| `glfw/` | GLFW, the library games and LWJGL open their windows and OpenGL contexts and read keys and the mouse with (`glfw-3.4.zip`); ThreadOS's platform for it - its windows, OSMesa's contexts - is ThreadOS's own code, in `apps/glfw` | 3.4 | zlib (`LICENSE.md`) | https://github.com/glfw/glfw/releases/download/3.4/glfw-3.4.zip (SHA-256 `b5ec004b2712fd08e8861dc271428f048775200a2df719ccf575143ba749a3e9`, computed on download) |
| `openal-soft/` | OpenAL Soft, the OpenAL implementation - 3D sound, which LWJGL gives Java games (Minecraft's every sound) - with what it carries inside: {fmt}, Microsoft's GSL, PFFFT and the default HRTF data set (`openal-soft-1.25.2.tar.bz2`); its backend for ThreadOS's sound stream is ThreadOS's own code, in `apps/openal` | 1.25.2 | LGPL-2 (GNU Library General Public License, version 2: `COPYING`); parts under BSD 3-clause (`BSD-3Clause`), PFFFT's BSD-style licence (`LICENSE-pffft`), {fmt} MIT (`fmt-11.2.0/LICENSE`), GSL MIT (`gsl/LICENSE`); the HRTF data based on MIT's KEMAR measurements (`docs/hrtf.txt`) | https://openal-soft.org/openal-releases/openal-soft-1.25.2.tar.bz2 (SHA-256 `1dbaac44e7579d5bc8847ca8db4b2e8b9fd3961041f35ee20def4958301e1089`, computed on download) |
| `lwjgl/` | LWJGL, the Lightweight Java Game Library: the Java bindings - and the native code under them - that Minecraft and other Java games reach GLFW, OpenGL, stb and the rest through; its core, GLFW, OpenGL, OpenAL, stb, tinyfd, FreeType and jemalloc (`lwjgl3-3.4.1.tar.xz`) | 3.4.1 (tag `3.4.1`) | BSD 3-clause (`LICENSE.md`); the OpenGL bindings' Khronos notice (`modules/lwjgl/opengl/khronos_license.txt`), tinyfd's zlib licence (`modules/lwjgl/tinyfd/tinyfd_license.txt`), stb's MIT or public domain and miniz's MIT in their sources | https://github.com/LWJGL/lwjgl3, tag `3.4.1` (commit `b800ccffab14396fc529ddb6c931b7c5c5226763`), packed with `git archive` (the paths under Trimmed); SHA-256 of the archive `b11741129b64a3a9eb5fa41409386eb5de0e49ecc76e981f65800dee8ee245c2` |
| `portablemc/` | PortableMC, a Minecraft launcher - a Python program that signs in to Microsoft, downloads a version of the game, its libraries and assets from Mojang, and starts it with java (`portablemc-4.4.1.tar.gz`, the release's source distribution) | 4.4.1 | GPL-3.0-only (`LICENSE`); a program of its own, which Python runs: nothing is linked with it | https://files.pythonhosted.org/packages/source/p/portablemc/portablemc-4.4.1.tar.gz (SHA-256 `f142173b8777dab2e78ad92df110d919bedc4a009b648d5351c4b7be5e8fc1e4`, as PyPI lists it); the project: https://github.com/mindstorm38/portablemc |
| `jemalloc/` | jemalloc, a memory allocator - the one LWJGL hands a Java game's native memory to, Minecraft's among them (`jemalloc-5.4.0.tar.bz2`, the release's archive) | 5.4.0 | BSD 2-clause (`COPYING`) | https://github.com/jemalloc/jemalloc/releases/download/5.4.0/jemalloc-5.4.0.tar.bz2 (SHA-256 `200776fac271093e7c2f21edd6d62657ecd2be578d9328633f2a86bfa6ef4f1d`, computed on download; `VERSION` in it: `5.4.0-0-g7a34f18502e7b222724097cdcd499b437d189acc`) |
| `jna/` | JNA, Java Native Access - Java calling C libraries without JNI code of its own; Minecraft's system report (OSHI) and its narrator use it (`jna-5.17.0.tar.xz`) | 5.17.0 (tag `5.17.0`; its native library 7.0.4) | Apache-2.0, taken under that one of its two licences (Apache-2.0 OR LGPL-2.1-or-later, `LICENSE`; the texts `AL2.0` and `LGPL2.1`) | https://github.com/java-native-access/jna, tag `5.17.0` (commit `695ae749e7bfd92f88324147c5d96b7129efec3e`), packed with `git archive` (the paths under Trimmed); SHA-256 of the archive `c94121ec252f68c7d6ef97fdca867824936eab619d4bbdbeb21252582e54a87e` |
| `sdl/` | SDL 2, the library games open their windows and OpenGL contexts and read keys, the mouse and the clipboard with - Luanti's (`SDL2-2.32.10.tar.gz`); its video driver for ThreadOS's windows, with OSMesa's contexts, is ThreadOS's own code, in `apps/sdl` | 2.32.10 | zlib (`LICENSE.txt`); the YUV conversion it builds in BSD-3-Clause (`src/video/yuv2rgb/LICENSE`) | https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz (SHA-256 `5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165`, computed on download; libsdl.org's copy is the same file) |
| `zstd-1.6.0.tar.gz` | Zstandard, a compression format and its library - the one Luanti stores map blocks and sends them in | 1.6.0 | BSD-3-Clause, taken under that one of its two licences (BSD or GPL-2.0-only: `LICENSE`, `COPYING`) | https://github.com/facebook/zstd/releases/download/v1.6.0/zstd-1.6.0.tar.gz (SHA-256 `2ba599ae2a257976278e7e71e998433a387bfd18aa7b78678229fd5d84f5e9b8`, as the release's .sha256 lists it) |
| `libzip-1.12.1.tar.xz` | libzip, reading and writing ZIP archives - Luanti's for the mods and games it installs from ContentDB | 1.12.1 | BSD-3-Clause (`LICENSE`) | https://github.com/nih-at/libzip/releases/download/v1.12.1/libzip-1.12.1.tar.xz (SHA-256 `c40062022a1963c80573d48f6070792297cecd7c6bffe3aefcac0d8b9bee8913`, computed on download; libzip.org's copy is the same file) |
| `libogg-1.3.6.tar.xz` | libogg, the Ogg container, under libvorbis | 1.3.6 | BSD-3-Clause (`COPYING`) | https://downloads.xiph.org/releases/ogg/libogg-1.3.6.tar.xz (SHA-256 `5c8253428e181840cd20d41f3ca16557a9cc04bad4a3d04cce84808677fa1061`, as Xiph's SHA256SUMS lists it) |
| `libvorbis-1.3.7.tar.xz` | libvorbis, the Vorbis audio codec - every sound of Luanti and its games is an Ogg Vorbis file | 1.3.7 | BSD-3-Clause (`COPYING`) | https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.xz (SHA-256 `b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b`, as Xiph's SHA256SUMS lists it) |
| `luanti/` | Luanti, a voxel game engine, with IrrlichtMt, Lua 5.1 and the small libraries it carries (`luanti-5.18.1.tar.gz`); Minetest Game, the game it is played with out of the box (`minetest_game-5.8.0.tar.gz`) | 5.18.1 (tag `5.18.1`); Minetest Game 5.8.0 (tag `5.8.0`) | Luanti's code LGPL-2.1-or-later (`LICENSE.txt`, `COPYING.LESSER`), its media CC BY-SA 3.0 and 4.0 with the exceptions `LICENSE.txt` lists; IrrlichtMt zlib (`irr/LICENSE`), Lua MIT (`lib/lua/COPYRIGHT`), mini-gmp LGPL-3.0-or-later or GPL-2.0-or-later, JsonCpp public domain or MIT, Lua BitOp MIT, the SHA-256 code OpenSSL's licence, lstrpack MIT, tiniergltf MIT (each in its source); Minetest Game's code LGPL-2.1-or-later and its media CC BY-SA 3.0 and others, per mod (`LICENSE.txt`, `mods/*/license.txt`) | https://github.com/luanti-org/luanti/archive/refs/tags/5.18.1.tar.gz (SHA-256 `bb471ca0499e890efa482b37dd6d7f81e4c212927fd3939a598831ba50368b62`, computed on download; the same files as the tag) and https://github.com/luanti-org/minetest_game/archive/refs/tags/5.8.0.tar.gz (SHA-256 `33a3bb43b08497a0bdb2f49f140a2829e582d5c16c0ad52be1595c803f706912`, computed on download) |

Trimmed, not modified:

- **musl**: only the x86_64, aarch64 and generic architecture
  directories are kept (`arch/`, `crt/` and the per-architecture
  subdirectories of `src/`); the other architectures' files are never
  built for ThreadOS. The aarch64 ones, for the ARM64 kernel's
  programs, came later from the same release archive (musl-1.2.5.tar.gz,
  SHA-256 `a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`).
- **QuickJS**: only the engine's core - `quickjs.c`, `libregexp.c`,
  `libunicode.c`, `dtoa.c`, `cutils.c` and their headers. Not the
  `qjs`/`qjsc` programs, `quickjs-libc` (its host for POSIX systems -
  ThreadOS has its own in `apps/js`), the Intl and Temporal extensions,
  or the tests.
- **litehtml**: `src/`, `include/` and the licences. Not the sample
  containers (cairo, Windows, Haiku), the support code, the build files
  or the documentation; and from gumbo only its sources (not the
  `.gperf` and `tag.in` they were generated from). Two files are built
  from a patched copy, `apps/browser/patches/`, which says what each
  change is and why - the directory here stays exactly upstream's.
- **zlib**: the archive is kept intact; the build compiles the library's
  fifteen C files from it, with the `zconf.h` it ships.
- **curl**: the archive is kept intact and configured by its own
  `configure` for musl (`CURL_*` in the `Makefile`): HTTP and file
  transfers with zlib, TLS through Mbed TLS, no IPv6, no Unix sockets,
  the resolver in the calling thread, and no built-in CA bundle (roots
  are given with `--cacert`). Only libcurl and the `curl` tool are
  built.
- **cacert**: the file as curl.se publishes it, unchanged; it goes into
  the initrd as `cacert.pem`, and musl's overlay serves it, with the
  roots in the disk's `roots.der` appended, at the paths Linux keeps a
  CA bundle at (`/etc/ssl/certs/ca-certificates.crt` and two more).
  Updating it is replacing the file.
- **Mbed TLS**: the archive is kept intact; its library is built by its
  own `library/Makefile` with the default `mbedtls_config.h` (`MBEDTLS_*`
  in the `Makefile`), and its `programs/test/selftest.c` becomes
  `mbedtest`. It reads `/dev/urandom` for entropy - outside glibc it
  does not use getrandom() - which musl's overlay makes up from the
  kernel's generator.
- **FreeType**: the archive is kept intact. The build compiles the
  modules `apps/fonts/ftmodule.h` names (TrueType, CFF, the hinters, the
  anti-aliasing renderer, WOFF through zlib), not FreeType's own list.
- **HarfBuzz**: only `src/`, `COPYING` and `README.md` of the release are
  kept: the archive is 20 MB, most of it test fonts, documentation and
  tools. The sources are unchanged; the build compiles `src/harfbuzz.cc`.
- **SQLite**: the amalgamation archive is kept intact and unpacked into
  the build directory (`scripts/unzipflat.py`). It is built thread-safe,
  without loadable extensions and without memory-mapped I/O, with the
  math functions and FTS5 (`SQLITE_OPTS` in the `Makefile`). The shell
  is SQLite's own `shell.c`.
- **FFmpeg**: the upstream source archive is kept intact. The 64-bit
  build enables only the MOV/MP4, MP3, WAV, AAC, FLAC, Ogg, Matroska and
  AVI demuxers and the codecs used for those formats. GPL and version 3
  components are disabled; no FFmpeg programs or network protocols are
  built. The player and kernel audio stream interface are our own code.
  The same archive is built a second time for WebKit's media, for
  either machine (`FFMPEG_MEDIA_A` in the `Makefile`): only the H.264,
  VP8, VP9, AAC, MP3, Opus, Vorbis and FLAC decoders, their parsers,
  libavfilter (a few filters) and libswresample, with musl's threads and
  FFmpeg's own SIMD; GPL and version 3 components still disabled.
- **GStreamer**: the five release archives are kept intact and built by
  meson (`GST_BUILD` in the `Makefile`), static, with every optional
  feature off (`-Dauto_features=disabled`) and only these plugins on:
  core's elements; base's app, audioconvert, audioresample, playback,
  typefind, videoconvertscale, volume and pbtypes, without GL or ORC;
  good's isomp4, matroska, audioparsers, autodetect and audiofx; bad's
  videoparsers (with the codecparsers library) and opusparse (on
  libopus, `opus/`), no GPL; and gst-libav.
  No registry, no debug log, no tools. The core is built with
  `gstreamer-static-full`, so that `gst_init` calls
  `gst_init_static_plugins`, which is ours
  (`apps/webkit/media/gststatic.c`), as is the sound sink
  (`apps/webkit/media/gstthreadossink.c`). Its pipeline parser needs
  flex on the host.
- **ACPICA**: the archive is kept intact and unpacked into the build
  directory. One line is patched in (`kernel/acpica/patches/acenv.h.patch`):
  the name of our host header, `kernel/acpica/acthreados.h`, checked
  before ACPICA's Linux host, since the compiler says `__linux__`. Only
  the interpreter's own components are compiled (`source/components/`:
  dispatcher, events, executer, hardware, namespace, parser, resources,
  tables, utilities), without `rsdump.c`, which belongs to its debugger;
  its string functions are used under names of their own (`memcpy` ->
  `acpi_memcpy`). The services it asks of the system are
  `kernel/acpios.c`.
- **iwlwifi**: not source and not built: the card will not run without
  the program its maker wrote for it, and the maker publishes it only as
  this file. It is loaded into the card, never into the kernel. The
  driver is our own code (`kernel/iwlwifi.c`).
- **WebKit**: the archive is kept intact; the files ThreadOS needs
  changed are patched in the build directory from `apps/webkit/patches/`,
  each patch saying why. JavaScriptCore runs with its baseline, DFG and
  FTL JITs and YARR's, and WebAssembly with its in-place interpreter and
  the BBQ and OMG JITs, on the PC; the ARM64 build has no FTL and no
  WebAssembly yet.
- **ICU**: the archive is kept intact. Its `common` and `i18n` libraries
  are compiled from the sources (`apps/webkit/icu.mk`); of its data
  file, the build keeps what `apps/webkit/icu-data.py` lists - the
  Unicode tables, normalization, collation and the formats of the root
  locale, English and Polish, 4 MB of the 32 - and drops code-page
  converters, transliteration, the spoof checker, character names and
  the word dictionaries of Chinese, Japanese, Thai, Lao, Khmer and
  Burmese.
- **GLib**: the archive is kept intact and built static by its own
  meson for ThreadOS (`Makefile`, "Libraries for WebKit's processes";
  `libc/meson-cross.ini.in`), with meson's downloads off - zlib is the
  tree's own, and `gvdb`, which the archive carries as a subproject, is
  built from it. Switched off: tests, introspection, translations,
  libmount, SELinux, extended attributes, libelf, sysprof, dtrace and
  the documentation. Its own fuzzers (`fuzzing/`) are what
  `scripts/fuzz_parsers.py` runs against it on the host.
- **libffi**: the archive is kept intact and built static by its
  `configure`, without the static trampolines (they read the kernel's
  headers, and serve only closures, which GLib does not make).
- **PCRE2**: the archive is kept intact and built static by its
  `configure`: the 8-bit library only, without the JIT (ThreadOS hands
  out no memory a program may both write and run).
- **libpng**: the archive is kept intact and built static by its
  `configure` against the tree's zlib.
- **libjpeg-turbo**: the archive is kept intact and built static by its
  CMake (`libc/cmake-cross.cmake.in`), without the SIMD code, which is
  written for NASM; the C it falls back on gives the same pixels. Its
  programs and tests are not built.
- **libxml2**: the archive is kept intact and built static by its meson,
  without Python, readline, HTTP, ICU or modules. Only the library is
  built (its default targets include a loadable module for its tests,
  which a static program cannot load).
- **fontconfig**: the archive is kept intact and built static by its
  meson, reading its configuration with libxml2 (no expat), with its
  object table made by the host's gperf; its programs, tests,
  documentation and translations are not built.
- **FreeType** (again): besides the trimmed build the system's programs
  draw with, `BUILD/libs64` gets the whole library from the same
  archive, built by its `configure` with zlib and libpng, for
  fontconfig and the web engine.
- **OpenSSL**: the archive is kept intact and built static by its
  `Configure` (`linux-x86_64`, the compiler `libc/threados-cc`): the two
  libraries only - no programs, tests or documentation - without the
  asynchronous jobs (they need ucontext), the secure heap (its guard
  pages and mlock mean nothing on ThreadOS), loadable engines and
  modules, and the kernel's crypto interface. It looks for certificates
  under `/etc/ssl`, where musl's overlay serves the CA bundle. Its own
  fuzzers (`fuzz/`) are what `scripts/fuzz_parsers.py` runs against it
  on the host, through `tests/fuzz/openssl_shim.c`.
- **nghttp2**: the archive is kept intact and built static by its
  `configure`, the library only (`--enable-lib-only`): not its server,
  client, proxy or Python bindings. The archive has no fuzzers;
  `tests/fuzz/nghttp2_harness.c` is ours.
- **libpsl**: the archive is kept intact and built static by its meson
  with the list from the archive (`list/public_suffix_list.dat`) built
  in, and no IDNA library: GLib turns international names into ASCII
  before libpsl sees them.
- **libsoup**: the archive is kept intact and built static by its meson
  against GLib, nghttp2, libpsl, SQLite and zlib from the tree, without
  Kerberos, NTLM's helper program, Brotli and zstd decoding, the check
  for a TLS backend at configure time, introspection, the tests and the
  documentation.
- **glib-networking**: the archive is kept intact and built by its meson
  with the OpenSSL backend (not GnuTLS) and the environment's proxies.
  Its modules are made to be loaded; ThreadOS loads none, so programs
  link their static library (`BUILD/libs64/lib/gio/modules`) and
  register it themselves, `g_io_openssl_load(NULL)`. The loadable module
  it makes first is the empty file `libc/threados-cc` writes for any
  `-shared` link, and its objects are position-independent
  (`b_staticpic`), as meson insists for what goes into a module.
- **libwebp**: the archive is kept intact and built static by its
  configure: the decoder, libwebpmux and libwebpdemux, sharpyuv; without
  the SSE4.1 and AVX2 code (ThreadOS is built for the first x86-64, and
  SSE2's is there), the OpenGL, SDL and other picture formats' tools,
  and the example programs.
- **libtasn1**: the archive is kept intact and only its library is
  built (`lib/`), static, without the documentation and the tools.
- **libgpg-error** and **libgcrypt**: the archives are kept intact and
  built static, libgcrypt against libgpg-error with threads; without
  assembly and without the code for AES-NI, SHA, PCLMUL, SSE4.1, AVX,
  AVX2, AVX-512, GFNI, PadLock and RDRAND (the first x86-64 again: the C
  of each is there), the jitter entropy source, the documentation, the
  tests and the languages.
- **libepoxy**: the archive is kept intact and built static by its meson
  with EGL and without GLX, X11, the tests and the documentation,
  against the Khronos headers in `khronos/`. ThreadOS has no libEGL for
  it to find: it says so (`epoxy_has_egl()`), and WebKit draws with
  Skia on the processor.
- **libxkbcommon**: the archive is kept intact and built static by its
  meson without X11, Wayland, the registry, the tools and the
  documentation; its keymap parser is made by the host's bison.
- **HarfBuzz** (above) is built a second time as libraries for WebKit
  (`BUILD/libs64`): `harfbuzz` with the libraries' FreeType and
  `harfbuzz-icu` with ICU, with the `hb-features.h` and pkg-config
  files meson would write; ICU gets `icu-uc.pc` and `icu-i18n.pc` the
  same way.

- **LLVM**: the archive is kept intact - cut with `split -b 45M` into
  four parts, as no file on GitHub may be over 100 MB; `cat` puts them
  together again and the Makefile checks the SHA-256 of the whole
  before it unpacks it. What a compiler does not need is not unpacked:
  LLDB, Flang, MLIR, BOLT, Polly, OpenMP, the offloading runtimes, the
  extra clang tools and every test suite. clang and lld are built by
  LLVM's own CMake, static, as one program (`llvm`) with the X86 and
  AArch64 back ends only, without zlib, zstd, libxml2 or plugins.
- **Mesa**: the archive is kept intact - cut with `split -b 45M` into
  two parts, as LLVM's is, and checked whole before it is unpacked.
  Only what makes GL is built: no GLX, EGL, GBM or DRI (ThreadOS has
  no window system Mesa knows), no Vulkan, OpenCL or video, no
  hardware driver, no on-disk shader cache. The OSMesa frontend Mesa
  removed in 25.1 is not in this archive: ThreadOS keeps it, from
  Mesa 25.0.7, in `apps/mesa/osmesa.c`, brought to 26.3's internals.
  One change is patched in (`apps/mesa/patches/`): llvmpipe's JIT asks
  for its code memory executable when it maps it, the only memory
  ThreadOS runs code from.
- **GLFW**: the release's archive, kept intact. Of its sources the
  common ones are built, the null platform's joystick (ThreadOS has
  none to report) and POSIX's threads, time and module loading; not
  X11, Wayland, Windows or macOS. ThreadOS's platform is in
  `apps/glfw`, and one change is patched in (`apps/glfw/patches/`):
  the line that adds it to GLFW's list of platforms, which is compiled
  into GLFW - under X11's number, the one LWJGL and the programs it
  runs expect on a system that is not Windows or macOS.
- **OpenAL Soft**: the archive is kept intact. Of it the library is built (`make openal`), static, with ThreadOS's backend (`apps/openal/threados.cpp`, copied in beside OpenAL's own) and the null one; the other backends (PipeWire, PulseAudio, ALSA, OSS, JACK, PortAudio, sndio, Solaris, SDL, the WAV writer), the EAX extensions, the utilities, examples and tests are not. `apps/openal/patches` adds the backend to OpenAL's build and its list of backends.
- **LWJGL**: the archive is `git archive` of the release's tag limited to `LICENSE.md`, `README.md` and `modules/lwjgl/` `core`, `core11`, `core17`, `core25`, `opengl`, `glfw`, `openal`, `stb`, `tinyfd`, `freetype` and `jemalloc` - the modules Minecraft uses that are built here; the rest (Vulkan and some fifty more bindings; the generator that wrote the bindings' Java and C from the Kotlin templates these modules keep; LWJGL's build) is not in it. Of what it has, the native code for Linux is built (`apps/lwjgl`, the Makefile's `lwjgl`), less io_uring (liburing); not that for Windows, macOS or FreeBSD. LWJGL's copies of libffi and of GLFW's headers are not used: libffi is the one in `libffi-*.tar.gz`, GLFW the one in `glfw/`. The OpenAL binding has no native code of its own (it calls OpenAL Soft's functions through dlsym); OpenAL Soft is the one in `openal-soft/`, linked into java too. Nor have the FreeType and jemalloc bindings, which LWJGL ships with builds of those libraries: java carries FreeType from `freetype-2.15.0.tar.xz` and jemalloc from `jemalloc-5.4.0.tar.bz2` (the archive before these two modules were added had SHA-256 `4fb81f5109599e169c91ed62e73875dbe36aad137d440991bc6467e24fcc0990`; the files it had are the same). The native code is linked into java (`make java`); the jar of the Java classes is built only for the tests (`t_lwjgl`, `t_mcnatives`).
- **CPython**: the archive is kept intact. On the disk it puts
  `/usr/lib/python3.15` without IDLE, turtle and Tk (ThreadOS has no
  Tk), ensurepip (it carries pip's archive, with the libraries pip
  vendors) or the test suite, and its bytecode at one optimisation
  level of three. The C modules that need a library ThreadOS does not
  have - curses, readline, the dbm databases, bz2, lzma, zstd, uuid -
  are not built.

- **OpenJDK**: the tag's tree as `git archive` packs it, without
  `test/` (the jtreg suites: 44,668 of the tree's 69,977 files and
  nearly half its size, which run only under jtreg on the machine
  that builds the JDK). Nothing else is left out. Of what it builds,
  ThreadOS's copy has no ZGC or Shenandoah, no JVMCI and no flight
  recorder, and no X11 or CUPS (`--enable-headless-only`; the
  Makefile's Java section and apps/java/patches say why). Its copy of
  FreeType is not built: the JDK is built with the whole FreeType of
  `freetype-2.15.0.tar.xz` that the system's libraries have
  (`--with-freetype=system`), the same release.

- **PortableMC**: the archive is kept intact. Of it the package
  `portablemc` (`make portablemc`) installs the `portablemc` module
  into python3.15's site-packages, with its bytecode, and
  `/usr/bin/portablemc`, ThreadOS's own (`apps/portablemc/portablemc.c`),
  which starts Python on it. `apps/portablemc/patches` changes it:
  it signs in with a code typed on another device (the way PortableMC 5,
  rewritten in Rust, does), and takes the java package's java without
  asking Mojang for theirs; each patch says why. PortableMC's optional
  use of certifi is not taken: Python finds the CA bundle ThreadOS
  keeps.

- **jemalloc**: the archive is kept intact. Its library is built
  static by its own `configure` (`make jemalloc`), with LWJGL's `je_`
  in front of its names, 4 KiB pages, and without its C++ operators
  or its use of `dlsym`; its programs, tests and documentation are
  not built. It is linked into java (`make java`).

- **JNA**: the archive is `git archive` of the release's tag limited to
  `LICENSE`, `AL2.0`, `LGPL2.1`, `README.md`, `common.xml` (the
  versions its build writes into the classes and the native library),
  `native/` without `native/libffi`, and `src/` - the native library's
  sources and JNA's own classes. Not in it: `contrib/` (jna-platform,
  the mappings of system libraries, which a program brings in its own
  jar), the tests, the prebuilt native libraries for every system in
  `lib/` and `dist/`, the documentation and the top-level Ant build
  (`build.xml`). Of `native/`, `dispatch.c` and `callback.c` are built
  for Linux (`apps/jna`, the Makefile's `jna`) with the libffi of
  `libffi-*.tar.gz`, not JNA's copy of it, and linked into java; the
  jar of the classes is built only for the test (`t_mcnatives`).

- **SDL**: the release's archive, kept intact. Its library is built
  static (`make sdl`) with ThreadOS's video driver
  (`apps/sdl/SDL_threadosvideo.c`, copied in beside SDL's own drivers)
  and its dummy one, OpenGL through OSMesa, POSIX's threads, timers and
  module loading, and the stand-in joystick; not its sound (Luanti's is
  OpenAL Soft's), haptics, HIDAPI, Vulkan, OpenGL ES or any of the
  Linux desktop's drivers and services (X11, Wayland, KMS, D-Bus, udev,
  IBus), nor its tests. `apps/sdl/patches` adds the driver to SDL's
  build and puts it first in its list of drivers.

- **zstd, libzip, libogg, libvorbis**: the release archives, kept
  intact. Each library is built static by its own CMake (`make luanti`
  builds them): zstd without its programs, tests or threads; libzip
  without its tools, tests, examples and documentation, and without
  encryption, bzip2, xz or zstd inside ZIP files (Deflate is what
  ContentDB's archives use); libogg and libvorbis without their
  documentation.

- **Luanti and Minetest Game**: both archives kept intact. Of Luanti
  the client is built (`make luanti`), with its own Lua 5.1 - not
  LuaJIT - and its copies of mini-gmp and JsonCpp; not the dedicated
  server, the unit tests or the benchmarks, gettext's translations,
  the curses console or the PostgreSQL, LevelDB, Redis and Prometheus
  back ends (maps are kept in SQLite). It draws through OpenGL 2.1 or
  3.2 (OSMesa's llvmpipe), not OpenGL ES. Two changes are patched in
  (`apps/luanti/patches`): ThreadOS starts programs with no
  environment, and with no HOME Luanti keeps its worlds and settings
  in the signed-in person's `/home/<name>` (with nobody signed in, in
  `/tmp`); and ThreadOS's network has no IPv6, so its defaults ask for
  IPv4 sockets. Its development test game
  (`games/devtest`) is not installed; Minetest Game is, whole, among
  its games.

## Fonts, outside this directory

The fonts the kernel draws with are cut out of their releases by
`scripts/mkfonts.py` and committed to `fonts/`, so building needs
neither fontTools nor the fonts themselves (`scripts/mknotices.py`
lists them in EXTRA, since they are not here):

- **DejaVu** 2.37 - `fonts/sans.ttf`, `bold.ttf`, `mono.ttf` (Sans,
  Sans Bold, Sans Mono): Bitstream Vera licence and public domain
  changes (`fonts/LICENSE-DejaVu.txt`); https://dejavu-fonts.github.io/
- **Inter** 4.1 - `fonts/inter.ttf`, `interb.ttf` (Regular, Bold), which
  Weave (docs/WEAVE.md) draws its text in: SIL Open Font Licence 1.1
  (`fonts/LICENSE-Inter.txt`), no reserved name;
  https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip
  (SHA-256 `9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e`,
  computed on download), the files in its `extras/ttf/` - TrueType
  outlines, which kernel/ttf.c reads, where the other files are CFF.
- **JetBrains Mono** 2.304 - `fonts/jbmono.ttf` (Regular), which Weave
  writes code and the terminal in: SIL Open Font Licence 1.1
  (`fonts/LICENSE-JetBrainsMono.txt`, the release's OFL.txt), no reserved
  name;
  https://github.com/JetBrains/JetBrainsMono/releases/download/v2.304/JetBrainsMono-2.304.zip
  (SHA-256 `6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf`,
  computed on download), its `fonts/ttf/JetBrainsMono-Regular.ttf` -
  TrueType outlines.
- **Source Serif 4** 4.005 - `fonts/serif.ttf`, `serifb.ttf` (Regular,
  Bold), which Notes writes a note in: SIL Open Font Licence 1.1
  (`fonts/LICENSE-SourceSerif4.txt`, the release's LICENSE.md) with the
  Reserved Font Name "Source", so the cut goes by "ThreadOS Serif";
  https://github.com/adobe-fonts/source-serif/releases/download/4.005R/source-serif-4.005_Desktop.zip
  (SHA-256 `549fdb8f9a682bd06944298621404969f6de77c2e422ff3b8244a1dcd6a0c425`,
  computed on download), its `TTF/SourceSerif4-Regular.ttf` and
  `TTF/SourceSerif4-Bold.ttf` - TrueType outlines.
- **What was trimmed**, from each: every character but ASCII, Latin-1,
  Latin Extended-A and a handful of typographic marks; the hinting
  instructions (`prep`, `fpgm`, `cvt `), which kernel/ttf.c does not
  run; and the layout tables (`GSUB`, `GPOS`, `GDEF`, `kern`), which it
  does not read. The outlines and the metrics are untouched, and the
  cut fonts are renamed ("... ThreadOS", and Source Serif's "ThreadOS
  Serif", without the name its licence reserves).
