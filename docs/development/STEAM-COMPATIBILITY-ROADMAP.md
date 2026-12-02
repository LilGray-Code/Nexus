# Retired: Steam compatibility direction

This document is retained only as a historical note so old links do not imply an active technical target.

Nexus development is focused on an independently designed operating system with its own kernel, native syscall contract, application ABI, services, package format, and drivers. The earlier proposal to add a Linux userspace/ABI or a Wine/Proton/Steam compatibility stack is **not an active project direction** and must not be used as the architecture for Nexus.

Existing operating systems may inform user experience ideas such as window management, settings, file handling, controller support, app discovery, audio mixing, graphics tools, or system recovery. Their kernels, syscalls, userland runtimes, libraries, device stacks, and package managers are not the foundation of Nexus and are not to be copied into the project.

Use these current native documents instead:

- [Nexus Gaming and Desktop Expansion](../architecture/GAMING-DESKTOP-EXPANSION.md)
- [Nexus Render Service](../architecture/NEXUS-RENDER-SERVICE.md)
- [Native App SDK](NATIVE-APP-SDK.md)
- [Software Ecosystem](SOFTWARE-ECOSYSTEM.md)
