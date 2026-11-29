# Modules in romfs/modules — where they come from

These files are prebuilt **nxredirect** exefs modules (based on exlaunch), licensed **GPL-2.0**.
They are shipped as separate files inside the application's romfs (aggregation, not linking):
the application copies the chosen variant to `atmosphere/contents/<TitleID>/exefs/subsdkN` on the console.

Source code of the modules: `nxredirect/` in this repository — https://github.com/qret/ModKitNX/tree/main/nxredirect (license and build instructions: `nxredirect/LICENSE`, `nxredirect/README.md`)

| variant | file | size | sha256 |
|---|---|---|---|
| autofix | autofix/subsdk | 58323 | `a5b18aa009c897d3ce7f7642a5895745ef8703cdb4ae2b98869b59d2179a1419` |
| autofix-earlyfs | autofix-earlyfs/subsdk | 58906 | `c92daa35a26d3880acd9dcf25509da6fbc247a4eae0e9fc1e7b2ac01d5f9b4cc` |
| plain | plain/subsdk | 27774 | `87f44195bb18b72f7d816aab1b01ae82594e03112989872e7a4da28e3d1cf1e2` |
| diag | diag/subsdk | 106192 | `3c7e525fc8e6fdce102f5c56457f7daed0c0ac41d181b70b078f17538b9b3569` |
| diag-gfx | diag-gfx/subsdk | 101368 | `0b5afbc3741841fab6149008d2d6db03f1090152bd85d75eb6060e2696af9269` |
| plain-gfx | plain-gfx/subsdk | 91031 | `a62c3973110af94b2487fb28417a4ad5bbac38f4a71f23e0eec355e14181f299` |
| autofix-diag | autofix-diag/subsdk | 117279 | `5da507b6bf2133bbcb2387092e43f083f4c19fca65b9b0fd28977042ddf3160d` |
| autofix-diag-gfx | autofix-diag-gfx/subsdk | 123917 | `7d5836b7719284272d5d1494421309f87e911ba0c881a191a603f85cb87ef66e` |
| autofix-diag-earlyfs | autofix-diag-earlyfs/subsdk | 117720 | `959490242925030f1b178d3934a7d9bca3d7377597566371cb9a6452ffea70a1` |

Each file can be rebuilt from the sources and compared byte for byte (WSL or Linux with devkitPro):
`bash nxredirect/build-romfs-modules.sh <build folder> --check romfs/modules`; sizes and sha256 are also in `manifest.json`.
This file and `manifest.json` are generated together with the modules; do not edit by hand.
