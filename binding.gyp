{
  "variables": {
    "enable_asan%": 0,
    "enable_tsan%": 0
  },
  "targets": [
    {
      "target_name": "faad2_native",
      "sources": [
        "native/addon.c",
        "native/decoder.c",
        "native/thread_pool.c",
        "native/async_dispatch.c",
        "faad2/libfaad/bits.c",
        "faad2/libfaad/cfft.c",
        "faad2/libfaad/common.c",
        "faad2/libfaad/decoder.c",
        "faad2/libfaad/drc.c",
        "faad2/libfaad/drm_dec.c",
        "faad2/libfaad/error.c",
        "faad2/libfaad/filtbank.c",
        "faad2/libfaad/hcr.c",
        "faad2/libfaad/huffman.c",
        "faad2/libfaad/ic_predict.c",
        "faad2/libfaad/is.c",
        "faad2/libfaad/lt_predict.c",
        "faad2/libfaad/mdct.c",
        "faad2/libfaad/mp4.c",
        "faad2/libfaad/ms.c",
        "faad2/libfaad/output.c",
        "faad2/libfaad/pns.c",
        "faad2/libfaad/ps_dec.c",
        "faad2/libfaad/ps_syntax.c",
        "faad2/libfaad/pulse.c",
        "faad2/libfaad/rvlc.c",
        "faad2/libfaad/sbr_dct.c",
        "faad2/libfaad/sbr_dec.c",
        "faad2/libfaad/sbr_e_nf.c",
        "faad2/libfaad/sbr_fbt.c",
        "faad2/libfaad/sbr_hfadj.c",
        "faad2/libfaad/sbr_hfgen.c",
        "faad2/libfaad/sbr_huff.c",
        "faad2/libfaad/sbr_qmf.c",
        "faad2/libfaad/sbr_syntax.c",
        "faad2/libfaad/sbr_tf_grid.c",
        "faad2/libfaad/specrec.c",
        "faad2/libfaad/ssr.c",
        "faad2/libfaad/ssr_fb.c",
        "faad2/libfaad/ssr_ipqf.c",
        "faad2/libfaad/syntax.c",
        "faad2/libfaad/tns.c"
      ],
      "include_dirs": [
        "faad2/include",
        "faad2/libfaad",
        "native"
      ],
      "defines": [
        "PACKAGE_VERSION=\"2.11.4\"",
        "NAPI_VERSION=8",
        "HAVE_INTTYPES_H=1",
        "HAVE_STDINT_H=1",
        "HAVE_MEMCPY=1",
        "HAVE_STRING_H=1",
        "HAVE_SYS_STAT_H=1",
        "HAVE_SYS_TYPES_H=1"
      ],
      "conditions": [
        [
          "OS=='linux'",
          {
            "libraries!": [
              "-lnode"
            ],
            "libraries": [
              "-lm",
              "-pthread"
            ],
            "defines": [
              "HAVE_STRINGS_H=1",
              "HAVE_LRINTF=1"
            ],
            "cflags": [
              "-O3",
              "-fPIC",
              "-pthread",
              "-Wall",
              "-Wno-unused-function",
              "-Wno-unused-variable"
            ]
          }
        ],
        [
          "OS=='mac'",
          {
            "defines": [
              "HAVE_STRINGS_H=1",
              "HAVE_LRINTF=1"
            ],
            "cflags": [
              "-O3",
              "-pthread",
              "-Wall",
              "-Wno-unused-function",
              "-Wno-unused-variable"
            ],
            "xcode_settings": {
              "OTHER_CFLAGS": [
                "-O3",
                "-pthread"
              ]
            }
          }
        ],
        [
          "OS=='win'",
          {
            "msvs_settings": {
              "VCCLCompilerTool": {
                "Optimization": 3,
                "AdditionalOptions": [
                  "/wd4244",
                  "/wd4267",
                  "/wd4305",
                  "/wd4996",
                  "/wd4702"
                ]
              }
            }
          }
        ],
        [
          "enable_asan==1 and (OS=='linux' or OS=='mac')",
          {
            "cflags": [
              "-fsanitize=address",
              "-fno-omit-frame-pointer",
              "-g",
              "-O1"
            ],
            "ldflags": [
              "-fsanitize=address"
            ]
          }
        ],
        [
          "enable_tsan==1 and (OS=='linux' or OS=='mac')",
          {
            "cflags": [
              "-fsanitize=thread",
              "-fno-omit-frame-pointer",
              "-g",
              "-O1"
            ],
            "ldflags": [
              "-fsanitize=thread"
            ]
          }
        ]
      ]
    }
  ]
}
