/*
 * SPDX-FileCopyrightText: Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 *
 * GC2145 CC reference profile from esp32-camera 2.1.7.
 * Commit: 202df95d7b1dc72e9303ad78f47b8dc9f339e6a1
 * Source: sensors/private_include/gc2145_settings.h
 * Source SHA256: d651757f843e6d142e4af6462025dcb475a82dbfa1111033981b575f947ea71f
 * Source lines: 607-634
 * Preserve repeated writes and order; AWB 4c/4d/4e is an indirect table.
 */
    {0xfe, 0x02}, // ref:607
    {0xc0, 0x01}, // ref:609 [5:4] CC mode [0]CCT enable
    {0xc1, 0x50}, // ref:611 D50/D65
    {0xc2, 0xf9}, // ref:612
    {0xc3, 0x00}, // ref:613 0
    {0xc4, 0xe8}, // ref:614 e0
    {0xc5, 0x48}, // ref:615
    {0xc6, 0xf0}, // ref:616
    {0xc7, 0x50}, // ref:619
    {0xc8, 0xf2}, // ref:620
    {0xc9, 0x00}, // ref:621
    {0xca, 0xe0}, // ref:622
    {0xcb, 0x45}, // ref:623
    {0xcc, 0xec}, // ref:624
    {0xcd, 0x45}, // ref:626
    {0xce, 0xf0}, // ref:627
    {0xcf, 0x00}, // ref:628
    {0xe3, 0xf0}, // ref:629
    {0xe4, 0x45}, // ref:630
    {0xe5, 0xe8}, // ref:631
    {0xfe, 0x00}, // ref:634
