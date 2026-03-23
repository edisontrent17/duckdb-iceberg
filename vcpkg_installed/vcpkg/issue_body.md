Package: zlib:arm64-osx@1.3.1

**Host Environment**

- Host: arm64-osx
- Compiler: AppleClang 17.0.0.17000603
- CMake Version: 4.1.2
-    vcpkg-tool version: 2026-02-21-82f3841f4f91e8389b7c7ddf61e6733683b2f67b
    vcpkg-scripts version: 62159a45e1 2026-02-27 (17 hours ago)

**To Reproduce**

`vcpkg install `

**Failure logs**

```
Downloading https://github.com/madler/zlib/archive/v1.3.1.tar.gz -> madler-zlib-v1.3.1.tar.gz
Successfully downloaded madler-zlib-v1.3.1.tar.gz
-- Extracting source /Users/minukolunu/vcpkg/downloads/madler-zlib-v1.3.1.tar.gz
-- Applying patch 0001-Prevent-invalid-inclusions-when-HAVE_-is-set-to-0.patch
-- Applying patch 0002-build-static-or-shared-not-both.patch
-- Applying patch 0003-android-and-mingw-fixes.patch
-- Using source at /Users/minukolunu/vcpkg/buildtrees/zlib/src/v1.3.1-2e5db616bf.clean
-- Configuring arm64-osx
-- Building arm64-osx-dbg
-- Building arm64-osx-rel
-- Installing: /Users/minukolunu/vcpkg/packages/zlib_arm64-osx/share/zlib/vcpkg-cmake-wrapper.cmake
-- Fixing pkgconfig file: /Users/minukolunu/vcpkg/packages/zlib_arm64-osx/lib/pkgconfig/zlib.pc
CMake Error at scripts/cmake/vcpkg_find_acquire_program.cmake:201 (message):
  Could not find pkg-config.  Please install it via your package manager:

      brew install pkg-config
Call Stack (most recent call first):
  scripts/cmake/vcpkg_fixup_pkgconfig.cmake:193 (vcpkg_find_acquire_program)
  buildtrees/versioning_/versions/zlib/3f05e04b9aededb96786a911a16193cdb711f0c9/portfile.cmake:43 (vcpkg_fixup_pkgconfig)
  scripts/ports.cmake:206 (include)



```

**Additional context**

<details><summary>vcpkg.json</summary>

```
{
  "dependencies": [
    "vcpkg-cmake",
    "avro-c",
    "curl",
    "openssl",
    "roaring",
    {
      "name": "aws-sdk-cpp",
      "features": [
        "sso",
        "sts",
        "identity-management"
      ]
    }
  ],
  "vcpkg-configuration": {
    "overlay-ports": [
      "./vcpkg_ports"
    ],
    "registries": [
      {
        "kind": "git",
        "repository": "https://github.com/duckdb/vcpkg-duckdb-ports",
        "baseline": "02558971ebafdbaa697a0704a3ed7ba365cd5495",
        "packages": [
          "vcpkg-cmake",
          "avro-c"
        ]
      }
    ]
  },
  "builtin-baseline": "84bab45d415d22042bd0b9081aea57f362da3f35",
  "overrides": [
    {
      "name": "openssl",
      "version": "3.6.0"
    },
    {
      "name": "aws-c-http",
      "version": "0.10.2"
    }
  ]
}

```
</details>
