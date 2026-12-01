# macOS development tools and opt-in desktop runtime dependencies.
# CMake requires Qt 6.11.2 exactly; see CONTRIBUTING.md for dependency scope.
brew "llvm"
brew "cppcheck"
brew "cmake"
brew "ninja"
brew "ccache"
# The quality gate resolves Ruff through PATH and fails without it; the macOS
# packager needs librsvg's rsvg-convert to render the icon set.
brew "ruff"
brew "librsvg"
# Homebrew's unversioned qtdeclarative tracks the latest Qt release, cannot
# satisfy the exact Qt 6.11.2 plus Vulkan requirement, and is used by no target
# in the tree. Build the canonical local Qt with
# `python3 scripts/package_macos.py qt` instead.
brew "vulkan-headers"
brew "vulkan-loader"
brew "molten-vk"
