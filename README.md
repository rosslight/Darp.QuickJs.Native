# Darp.QuickJs.Native

[![NuGet](https://img.shields.io/nuget/v/Darp.QuickJs.Native.svg)](https://www.nuget.org/packages/Darp.QuickJs.Native)
[![Build](https://github.com/rosslight/Darp.QuickJs.Native/actions/workflows/build-package.yml/badge.svg)](https://github.com/rosslight/Darp.QuickJs.Native/actions/workflows/build-package.yml)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](https://github.com/rosslight/Darp.QuickJs.Native/blob/main/LICENSE.md)

`darp-quickjs`, a [QuickJS-ng](https://github.com/quickjs-ng/quickjs) executable that runs one plain-JavaScript
bundle as a server speaking framed messages over stdio, such as a language server. Apps ship it with their bundles,
so their users need neither Node.js nor anything else installed.

```sh
darp-quickjs server.js
```

## Supported runtimes

| OS | x64 | Arm64 | Needs |
| --- | --- | --- | --- |
| Windows | `win-x64` | `win-arm64` | Windows 10 or later |
| Linux | `linux-x64` | `linux-arm64` | Nothing: statically linked with musl, it runs on glibc and musl distributions alike |
| macOS | `osx-x64` | `osx-arm64` | macOS 11 or later |

CI tests the packed package on native runners for all six runtimes.

## In an app

The package's build targets put the host into the app's output and publish folder:

| App | Host |
| --- | --- |
| With a runtime identifier, including single-file and NativeAOT apps | `helpers/quickjs/darp-quickjs` (`.exe` on Windows) |
| Without one | `helpers/quickjs/<rid>/darp-quickjs`, for each of the six runtimes |

Look for the host of the machine's runtime in `helpers/quickjs/<rid>/` first: an app published into a folder that
held another publish may still have that one's host directly in `helpers/quickjs/`. The notices of what the host
contains are in `helpers/quickjs/THIRD-PARTY-NOTICES.txt`. A single-file app keeps the
host beside it, since the operating system starts the host from its own file.

On Linux and macOS the build sets the host's execute bit. Windows has none: an app published on Windows for Linux or
macOS gets the host without it, as it gets its own executable. Set it before starting the host, for example with
`File.SetUnixFileMode`.

## The host interface

A bundle is a classic script, not a module, such as esbuild's `--format=iife` output. It sees the standard JavaScript
built-ins of QuickJS-ng, which include `queueMicrotask` and `performance.now()`, and in addition:

| Global | What it does |
| --- | --- |
| `host.onmessage` | Set by the bundle: called with each message from stdin, a string |
| `host.send(message)` | Writes a message, a string, to stdout, framed with `Content-Length` as in the Language Server Protocol |
| `host.log(text)` | Writes a line to stderr |
| `host.readFile(path)` | Returns a UTF-8 file's text without its byte order mark; throws a `TypeError` when it cannot |
| `host.exit(status)` | Ends the process with the status once the current callback returns |
| `setTimeout(callback, delay, ...args)`, `clearTimeout(id)` | As in browsers |
| `console.log`, `info`, `warn`, `error`, `debug` | Write their values to stderr, objects as JSON and errors with their stack |

The host takes turns between messages and due timers, and runs the promise jobs after each. A callback that throws,
and a promise rejected without a handler, are logged to stderr; the server goes on. The process ends with status 1
when stdin closes before `host.exit`, when a message has an invalid header, and when the JavaScript heap reaches its
limit of 1 GiB, so that a client can start a new one. The JavaScript stack has 4 MiB, and messages and files may have
up to 64 MiB.

The interface is small on purpose: a few lines of JavaScript provide it on another engine, such as Node.js, so the
same bundle runs there too.

## Build locally

The hosts are cross-compiled with [Zig](https://ziglang.org) from Linux, x64 or Arm64, for all six runtimes. The
script downloads the Zig version it names and checks its hash. Its output depends only on the sources and that
version, so a build reproduces the released executables byte for byte.

```sh
git submodule update --init
scripts/build-native.sh                # all six, or name runtime identifiers
dotnet pack src/Darp.QuickJs.Native -c Release -o artifacts/packages
tests/prove.sh linux-x64               # the packed package in an app, published in four ways
```

## Releases

Tags include the package's and QuickJS-ng's versions, for example `v0.1.0+quickjs.0.18.0`. The QuickJS-ng version
matches the `native/quickjs` submodule; a scheduled workflow opens a pull request for each new release of it.

## License

[Apache 2.0](https://github.com/rosslight/Darp.QuickJs.Native/blob/main/LICENSE.md). The executables contain
QuickJS-ng and other code under their own licenses: see
[THIRD-PARTY-NOTICES.txt](https://github.com/rosslight/Darp.QuickJs.Native/blob/main/THIRD-PARTY-NOTICES.txt).
