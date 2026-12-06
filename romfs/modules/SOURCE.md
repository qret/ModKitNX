# Modules in romfs/modules — where they come from

These files are prebuilt **nxredirect** exefs modules (based on exlaunch), licensed **GPL-2.0**.
They are shipped as separate files inside the application's romfs (aggregation, not linking):
the application copies the chosen variant to `atmosphere/contents/<TitleID>/exefs/subsdkN` on the console.

Source code of the modules: `nxredirect/` in this repository — https://github.com/qret/ModKitNX/tree/main/nxredirect (license and build instructions: `nxredirect/LICENSE`, `nxredirect/README.md`)

| variant | file | size | sha256 |
|---|---|---|---|
| autofix | autofix/subsdk | 58858 | `2b6f1adb0fae1ded9a9a9945f8ae8a9efb15f438aef1ed9a2dc020c8e1384613` |
| autofix-earlyfs | autofix-earlyfs/subsdk | 59476 | `9c2147e334a521761e5144e98f4751f68158d022c79998c1944f2d3fe76066c1` |
| plain | plain/subsdk | 27774 | `116fcd26fc09b055775e8b858cf9c01f76455738a9995194fbfefc2adfc51f91` |
| diag | diag/subsdk | 112717 | `1b73af49bd846227eea1c10c5e556e026db2ac5c58a39c6621a137f18fabe834` |
| diag-gfx | diag-gfx/subsdk | 109029 | `426df6f79328314775b2c1d6a0e2bd7a06858f32cb5ac597dbca1ac8f3ab43cc` |
| plain-gfx | plain-gfx/subsdk | 91114 | `6e5d56d5fe67eb8cefc5aedf2ef723fa1ed65bf075f445d3b3e9e518abe1b530` |
| autofix-diag | autofix-diag/subsdk | 124650 | `33ba965d703024b7c5cc3f2f3cfd019c94295ca9947c18170a8ee80f1d1ef4ce` |
| autofix-diag-gfx | autofix-diag-gfx/subsdk | 136618 | `3edaee60af9d492d9269c7284cd7ec1b77be6b585c5468be6b8c0d5c4c44dad9` |
| autofix-diag-earlyfs | autofix-diag-earlyfs/subsdk | 126285 | `0a7b367e2663fca95d9acb699bbc4e8a24e6c08211f009c0f1cb2d389ffe54ba` |

Each file can be rebuilt from the sources and compared byte for byte (WSL or Linux with devkitPro):
`bash nxredirect/build-romfs-modules.sh <build folder> --check romfs/modules`; sizes and sha256 are also in `manifest.json`.
This file and `manifest.json` are generated together with the modules; do not edit by hand.
