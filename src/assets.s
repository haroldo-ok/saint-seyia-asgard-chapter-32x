        .section .rodata,"a",@progbits
        .balign 16
        .global _assets_bin
_assets_bin:
        .incbin "obj/assets.bin"
        .balign 4
        .global _assets_bin_end
_assets_bin_end:
