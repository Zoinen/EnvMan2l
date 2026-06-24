# EnvMan2l — Environment Manager plugin for far2l

A C++ port of [EnvMan](https://github.com/CyberShadow/EnvMan) (originally written in Delphi by Vladimir Panteleev) for [far2l](https://github.com/elfmz/far2l), the Linux/macOS port of Far Manager.

## What it does

Manages named sets of environment-variable assignments inside a running far2l session. Each "entry" is a named group of `NAME=VALUE` pairs that can be toggled on or off. When enabled, those variables are applied to the far2l process and inherited by every shell or tool launched from it.

## Build

```bash
# Clone far2l for its headers (no need to build it)
git clone --depth=1 https://github.com/elfmz/far2l.git /tmp/far2l

git clone https://github.com/Zoinen/EnvMan2l.git
cd EnvMan2l
make FAR2L=/tmp/far2l
```

## Install

```bash
make install FAR2L=/tmp/far2l PREFIX=~/.local
# installs to: ~/.local/lib/far2l/Plugins/envman/plug/envman.far-plug-mb
```

Restart far2l (or reload plugins with F11) after installing.

## Usage

Open via **F11 → Environment Manager**, or use the command prefix:

```
envman:            # open the menu
envman:+MySet      # enable entry named "MySet"
envman:-MySet      # disable it
envman:*MySet      # toggle it
```

### Menu keys

| Key | Action |
|-----|--------|
| Enter / Space | Toggle entry on/off |
| `+` / `-` | Enable / disable |
| Ins | Create new entry |
| Del | Delete entry |
| F4 | Edit entry |
| F5 | Copy entry |
| Ctrl-↑/↓ | Reorder entries |
| F2 | Force-apply now |

## Entry format

Each entry is a named set of `NAME=VALUE` lines. You can reference existing variables with `%VAR%` syntax:

```
PATH=%PATH%:/opt/mytools/bin
DEBUG=1
MYAPP_HOME=/opt/myapp
```

Entries are persisted to `~/.config/far2l/Plugins/EnvMan/entries.cfg`.

## License

MIT
