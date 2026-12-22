# Sourced by tests/run_tests.sh and scripts/verify-formal.sh. On a Mac, points
# the Vulkan loader at a validation layer it can load, and sets VK_LAYER_DIR to
# the temporary directory made for it, which the caller removes on exit (empty
# when there was nothing to do).
#
# Homebrew's validation layer manifest names its dylib bare, for dyld to find
# on its search path, which does not include Homebrew's lib/: the layer is
# then listed but fails to load. DYLD_* cannot fix that here, since SIP strips
# it from anything run through a system binary (/usr/bin/perl, /bin/bash).
# Instead hand the loader a copy of the manifest whose library_path is absolute.
VK_LAYER_DIR=""
if [[ "$(uname -s)" == "Darwin" && -z "${VK_LAYER_PATH:-}" ]] && command -v brew >/dev/null 2>&1; then
    BREW_PREFIX="$(brew --prefix)"
    VK_VAL_MANIFEST="$BREW_PREFIX/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json"
    VK_VAL_DYLIB="$BREW_PREFIX/lib/libVkLayer_khronos_validation.dylib"
    if [[ -f "$VK_VAL_MANIFEST" && -f "$VK_VAL_DYLIB" ]]; then
        VK_LAYER_DIR="$(mktemp -d -t bro-vk-layers)"
        sed "s|\"library_path\": *\"[^\"]*\"|\"library_path\": \"$VK_VAL_DYLIB\"|" \
            "$VK_VAL_MANIFEST" > "$VK_LAYER_DIR/VkLayer_khronos_validation.json"
        export VK_LAYER_PATH="$VK_LAYER_DIR"
    fi
fi
