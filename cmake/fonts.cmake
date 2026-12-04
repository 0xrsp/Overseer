# Fallback fonts through DirectWrite + Direct2D (app/font_dwrite.cpp): color emoji and CJK from the system fonts.
# Windows SDK only; WIC (windowscodecs) is already linked. Delay-loaded like every other import of ade.dll
# (cmake/cef.cmake): CEF's sandboxed subprocesses load ade.dll too.
target_link_libraries(ade PRIVATE dwrite d2d1 delayimp)
target_link_options(ade PRIVATE /DELAYLOAD:dwrite.dll /DELAYLOAD:d2d1.dll)
