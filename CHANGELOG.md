# Changelog

## [0.1.0+quickjs.0.18.0](https://github.com/rosslight/Darp.QuickJs.Native/compare/v0.0.0+quickjs.0.18.0...v0.1.0+quickjs.0.18.0) (2026-12-01)


### Features

* give bundles a console that writes to stderr ([ec88d6e](https://github.com/rosslight/Darp.QuickJs.Native/commit/ec88d6e981263bf87746854104d58b49547c36d9))
* link the Linux hosts statically against musl ([a5b698d](https://github.com/rosslight/Darp.QuickJs.Native/commit/a5b698d00f593b07ffe3bcc5138eca24da813349))
* package the hosts with targets that put them in helpers/quickjs ([e0a1058](https://github.com/rosslight/Darp.QuickJs.Native/commit/e0a10581c990e6ba1f2139ccb0c2509fe0762691))
* run a JavaScript bundle as a stdio server on QuickJS-ng ([f2de310](https://github.com/rosslight/Darp.QuickJs.Native/commit/f2de3101cdadf45ece290e295ffaed69350fe9bd))


### Bug Fixes

* include the notices of QuickJS-ng's Unicode data and atomics header ([580db5d](https://github.com/rosslight/Darp.QuickJs.Native/commit/580db5d65c31225a03d97e48d65283f23898af98))
* put each runtime's host in helpers/quickjs/&lt;rid&gt;/ in every layout ([f843292](https://github.com/rosslight/Darp.QuickJs.Native/commit/f8432925ecd3ac1c86d27fac71e7ef3b8c919eab))
* read only regular files, and fail at once for anything else ([226b16d](https://github.com/rosslight/Darp.QuickJs.Native/commit/226b16d5a3adf3086a8f632ef12af546c60e54d2))
* refuse device paths in host.readFile on Windows ([5635555](https://github.com/rosslight/Darp.QuickJs.Native/commit/56355550a7af548ec7257487758b453ecb0ad120))
* refuse files on network drives and shares in host.readFile on Windows ([d272354](https://github.com/rosslight/Darp.QuickJs.Native/commit/d2723549c81368e127d5968249a089ecc884306b))
* run every message that arrived whole before stdin closed ([32611fd](https://github.com/rosslight/Darp.QuickJs.Native/commit/32611fd2524a9586ac805ac35eb882b45ac3c8c4))
* set the host's execute bit in folders whose paths have a $ ([b1701b4](https://github.com/rosslight/Darp.QuickJs.Native/commit/b1701b45f683c43ac22515e385165dcb5d7254ca))
* ship the host's license with it ([b184c0c](https://github.com/rosslight/Darp.QuickJs.Native/commit/b184c0cb84f37e71a635ab4803d4e7e067124d0c))
* **tests:** give NuGet Windows paths when the proof runs in Git Bash ([444c6ef](https://github.com/rosslight/Darp.QuickJs.Native/commit/444c6ef32d16162edfa67f2bc7cbc613c534bc35))
