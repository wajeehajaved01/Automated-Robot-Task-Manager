# WareSync — Phase 1

WareSync is a native Linux desktop application for warehouse and robot task management. This repository currently contains the Phase 1 GUI foundation only: a GTK 4 window with header, sidebar navigation, placeholder pages and theme.

## Dependencies (Ubuntu)

```bash
sudo apt update
sudo apt install build-essential pkg-config libgtk-4-dev
```

Optional tools:

```bash
sudo apt install gnome-icon-theme adwaita-icon-theme
```

## Build and run

```bash
make
make run
```

Clean build artifacts:

```bash
make clean
```

The app loads `assets/styles/theme.css` from the current directory or from one directory above it. Run `make run` from the project root.

## Project structure

```
src/
  main.c
  ui/
    app.c app.h
    header.c header.h
    sidebar.c sidebar.h
    pages.c pages.h
assets/styles/theme.css
Makefile
README.md
.gitignore
```

## Scope

Phase 1 implements navigation and placeholder pages only. No simulation, scheduling, inventory, backend integration or concurrency logic is included.
