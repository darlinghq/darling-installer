# darling-installer

darling-installer offers a replacement for the OS X Installer and related utilities in [Darling](https://github.com/darlinghq/darling). It isn't intended for standalone use.

It builds:

- `installer`, which also runs as `pkgutil` and `uninstaller`
- `libdarling-installer.dylib`, the same installation engine as a library ([InstallerEngine.h](src/engine/InstallerEngine.h))
- `Installer.app`, a window for the engine that opens `.pkg` and `.mpkg` files, when Darling is built with its GUI component

| Path | Contents |
|---|---|
| `src/archive`, `src/bom` | Readers for package archives and bills of materials |
| `src/pkg` | Package handling and the receipts database |
| `src/engine`, `src/app` | The library interface and `Installer.app` |
| `tests` | Tests |

## Building

This repository is built as part of Darling, where it's the `src/external/installer` submodule. See the [build instructions](https://docs.darlinghq.org/build-instructions.html).

## Testing

There's no test target.

`tests/scripted-package.sh` builds small packages with install scripts and installs them. Run it inside a disposable Darling prefix. It takes the path of the `installer` to test as an optional argument.

`tests/archive-reader.cpp` tests reading compressed archive entries. It has to be built by hand with the sources in `src/archive`.

## Contributing

See [Contributing](https://docs.darlinghq.org/contributing/index.html) for how to submit a pull request.

## License

See [LICENSE](LICENSE).
