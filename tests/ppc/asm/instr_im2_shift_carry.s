# srad/sraw XER[CA] for every shift amount (IM2 0162, upstream 02a002f8); adde r6, r0, r0 reads CA.
test_srad_ca_1:
  #_ REGISTER_IN r4 0x8000000000000000
  #_ REGISTER_IN r5 0x40
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_srad_ca_2:
  #_ REGISTER_IN r4 0x8000000000000000
  #_ REGISTER_IN r5 0x64
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_srad_ca_3:
  #_ REGISTER_IN r4 0x8000000000000000
  #_ REGISTER_IN r5 0x7F
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_srad_ca_4:
  #_ REGISTER_IN r4 0x8000000000000001
  #_ REGISTER_IN r5 0x40
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_srad_ca_5:
  #_ REGISTER_IN r4 0x5
  #_ REGISTER_IN r5 0x40
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0x0000000000000000
  #_ REGISTER_OUT r6 0x0000000000000000

test_srad_ca_6:
  #_ REGISTER_IN r4 0x8000000000000000
  #_ REGISTER_IN r5 0x3F
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000000

test_sraw_ca_1:
  #_ REGISTER_IN r4 0x80000000
  #_ REGISTER_IN r5 0x20
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_sraw_ca_2:
  #_ REGISTER_IN r4 0x80000000
  #_ REGISTER_IN r5 0x21
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_sraw_ca_3:
  #_ REGISTER_IN r4 0x80000000
  #_ REGISTER_IN r5 0x3F
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_sraw_ca_4:
  #_ REGISTER_IN r4 0xC0000000
  #_ REGISTER_IN r5 0x20
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001

test_sraw_ca_5:
  #_ REGISTER_IN r4 0x7FFFFFFF
  #_ REGISTER_IN r5 0x28
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0x0000000000000000
  #_ REGISTER_OUT r6 0x0000000000000000

test_sraw_ca_6:
  #_ REGISTER_IN r4 0x80000000
  #_ REGISTER_IN r5 0x1F
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000000

# Only rB[57:63] counts: 0x80 shifts by 0, CA stays clear.
test_im2_srad_mask_wrap:
  #_ REGISTER_IN r4 0x8000000000000001
  #_ REGISTER_IN r5 0x80
  srad r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0x8000000000000001
  #_ REGISTER_OUT r6 0x0000000000000000

# Negative odd value: a one bit shifted out sets CA and the result rounds toward -inf.
test_im2_srad_round_down:
  #_ REGISTER_IN r4 0xFFFFFFFFFFFFFFF9
  #_ REGISTER_IN r5 0x1
  srad. r3, r4, r5
  adde r6, r0, r0
  mfcr r7
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFC
  #_ REGISTER_OUT r6 0x0000000000000001
  #_ REGISTER_OUT r7 0x80000000

test_im2_srad_exact_negative:
  #_ REGISTER_IN r4 0xFFFFFFFFFFFFFFF8
  #_ REGISTER_IN r5 0x2
  srad. r3, r4, r5
  adde r6, r0, r0
  mfcr r7
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFE
  #_ REGISTER_OUT r6 0x0000000000000000
  #_ REGISTER_OUT r7 0x80000000

test_im2_srad_zero_result:
  #_ REGISTER_IN r4 0x7FFFFFFFFFFFFFFF
  #_ REGISTER_IN r5 0x7F
  srad. r3, r4, r5
  adde r6, r0, r0
  mfcr r7
  blr
  #_ REGISTER_OUT r3 0x0000000000000000
  #_ REGISTER_OUT r6 0x0000000000000000
  #_ REGISTER_OUT r7 0x20000000

# sraw uses only the low word of rS and rB[58:63]; 0x40 shifts by 0.
test_im2_sraw_low_word:
  #_ REGISTER_IN r4 0xFFFFFFFF00000010
  #_ REGISTER_IN r5 0x4
  sraw. r3, r4, r5
  adde r6, r0, r0
  mfcr r7
  blr
  #_ REGISTER_OUT r3 0x0000000000000001
  #_ REGISTER_OUT r6 0x0000000000000000
  #_ REGISTER_OUT r7 0x40000000

test_im2_sraw_mask_wrap:
  #_ REGISTER_IN r4 0x0000000080000001
  #_ REGISTER_IN r5 0x40
  sraw r3, r4, r5
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFF80000001
  #_ REGISTER_OUT r6 0x0000000000000000

test_im2_sraw_shift_out_ones:
  #_ REGISTER_IN r4 0x00000000FFFFFFFF
  #_ REGISTER_IN r5 0x1F
  sraw. r3, r4, r5
  adde r6, r0, r0
  mfcr r7
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000001
  #_ REGISTER_OUT r7 0x80000000

# Immediate forms: shift 0 clears CA.
test_im2_srawi_zero:
  #_ REGISTER_IN r4 0x0000000080000000
  srawi r3, r4, 0
  adde r6, r0, r0
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFF80000000
  #_ REGISTER_OUT r6 0x0000000000000000

test_im2_sradi_max:
  #_ REGISTER_IN r4 0x8000000000000000
  sradi. r3, r4, 63
  adde r6, r0, r0
  mfcr r7
  blr
  #_ REGISTER_OUT r3 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT r6 0x0000000000000000
  #_ REGISTER_OUT r7 0x80000000
