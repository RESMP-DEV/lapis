# macOS development tools and opt-in desktop runtime dependencies.
# CMake requires Qt 6.11.2 exactly; see CONTRIBUTING.md for dependency scope.
brew "llvm"
brew "cppcheck"
brew "cmake"
brew "ninja"
brew "ccache"
# Homebrew's unversioned qtdeclarative tracks the latest Qt release and cannot
# satisfy the exact Qt 6.11.2 plus Vulkan requirement. Build the canonical local
# Qt with `python3 scripts/package_macos.py qt` instead.
brew "qtdeclarative"
brew "vulkan-headers"
brew "vulkan-loader"
brew "molten-vk"
