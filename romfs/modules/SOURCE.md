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
| diag | diag/subsdk | 112717 | `6339c7a46aa04e4fa3e976f42a201cdb5dc654b3b0342e53c4a93132500921be` |
| diag-gfx | diag-gfx/subsdk | 109044 | `ea357deeee8355f1b1f0066e3e00d2f7a904400f2ff6cb569b9891565ca34d62` |
| plain-gfx | plain-gfx/subsdk | 91031 | `a62c3973110af94b2487fb28417a4ad5bbac38f4a71f23e0eec355e14181f299` |
| autofix-diag | autofix-diag/subsdk | 124150 | `e38b7fe191e801401b5c9235d40873cf5d1ce7d04dca5d175a7c482d9f82b3cc` |
| autofix-diag-gfx | autofix-diag-gfx/subsdk | 135210 | `cdf37e9189d46a7919eb9ed0163fb1deb887ea25118fb95935897534ebc28c1b` |
| autofix-diag-earlyfs | autofix-diag-earlyfs/subsdk | 124749 | `fee3c5d0bd222794cda4b8e54faa0d93dd4e0821ce8f4670d5a8a6fcff55188c` |

Each file can be rebuilt from the sources and compared byte for byte (WSL or Linux with devkitPro):
`bash nxredirect/build-romfs-modules.sh <build folder> --check romfs/modules`; sizes and sha256 are also in `manifest.json`.
This file and `manifest.json` are generated together with the modules; do not edit by hand.
