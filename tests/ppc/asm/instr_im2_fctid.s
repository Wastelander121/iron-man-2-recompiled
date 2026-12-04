# fctid/fctidz saturation at 2^63 (IM2 0163, upstream c9f19382) and rounding modes.
test_fctid_sat_1:
  #_ REGISTER_IN f0 0x43E0000000000000
  fctid f1, f0
  blr
  #_ REGISTER_OUT f1 0x7FFFFFFFFFFFFFFF

test_fctid_sat_2:
  #_ REGISTER_IN f0 0x43E158E460913D00
  fctid f1, f0
  blr
  #_ REGISTER_OUT f1 0x7FFFFFFFFFFFFFFF

test_fctid_sat_3:
  #_ REGISTER_IN f0 0x43DFFFFFFFFFFFFF
  fctid f1, f0
  blr
  #_ REGISTER_OUT f1 0x7FFFFFFFFFFFFC00

test_fctid_sat_4:
  #_ REGISTER_IN f0 0xC3E0000000000000
  fctid f1, f0
  blr
  #_ REGISTER_OUT f1 0x8000000000000000

test_fctid_sat_5:
  #_ REGISTER_IN f0 0xC3E158E460913D00
  fctid f1, f0
  blr
  #_ REGISTER_OUT f1 0x8000000000000000

test_fctidz_sat_1:
  #_ REGISTER_IN f0 0x43E0000000000000
  fctidz f1, f0
  blr
  #_ REGISTER_OUT f1 0x7FFFFFFFFFFFFFFF

test_fctidz_sat_2:
  #_ REGISTER_IN f0 0x43E158E460913D00
  fctidz f1, f0
  blr
  #_ REGISTER_OUT f1 0x7FFFFFFFFFFFFFFF

test_fctidz_sat_3:
  #_ REGISTER_IN f0 0x43DFFFFFFFFFFFFF
  fctidz f1, f0
  blr
  #_ REGISTER_OUT f1 0x7FFFFFFFFFFFFC00

test_fctidz_sat_4:
  #_ REGISTER_IN f0 0xC3E0000000000000
  fctidz f1, f0
  blr
  #_ REGISTER_OUT f1 0x8000000000000000

test_fctidz_sat_5:
  #_ REGISTER_IN f0 0xC3E158E460913D00
  fctidz f1, f0
  blr
  #_ REGISTER_OUT f1 0x8000000000000000

# NaN, infinities and signed zero.
test_im2_fctid_specials:
  #_ REGISTER_IN f0 0x7FF8000000000000
  #_ REGISTER_IN f2 0x7FF0000000000000
  #_ REGISTER_IN f4 0xFFF0000000000000
  #_ REGISTER_IN f6 0x8000000000000000
  fctid f1, f0
  fctid f3, f2
  fctid f5, f4
  fctidz f7, f6
  blr
  #_ REGISTER_OUT f1 0x8000000000000000
  #_ REGISTER_OUT f3 0x7FFFFFFFFFFFFFFF
  #_ REGISTER_OUT f5 0x8000000000000000
  #_ REGISTER_OUT f7 0x0000000000000000

# Round to nearest, ties to even (FPSCR[RN]=0); fctidz always truncates.
test_im2_fctid_ties_even:
  #_ REGISTER_IN f0 0x4004000000000000
  #_ REGISTER_IN f2 0x400C000000000000
  #_ REGISTER_IN f4 0xC004000000000000
  #_ REGISTER_IN f6 0x4007333333333333
  fctid f1, f0
  fctid f3, f2
  fctid f5, f4
  fctidz f7, f6
  blr
  #_ REGISTER_OUT f1 0x0000000000000002
  #_ REGISTER_OUT f3 0x0000000000000004
  #_ REGISTER_OUT f5 0xFFFFFFFFFFFFFFFE
  #_ REGISTER_OUT f7 0x0000000000000002

# mtfsf selects the rounding mode for fctid, mffs reads it back; RN is restored to 0 before returning.
test_im2_fctid_rounding_modes:
  #_ REGISTER_IN f0 0x4006000000000000
  #_ REGISTER_IN f20 0x0000000000000001
  #_ REGISTER_IN f21 0x0000000000000002
  #_ REGISTER_IN f22 0x0000000000000003
  #_ REGISTER_IN f23 0x0000000000000000
  mtfsf 0xff, f20
  fctid f1, f0
  mffs f11
  mtfsf 0xff, f21
  fctid f2, f0
  mtfsf 0xff, f22
  fctid f3, f0
  mtfsf 0xff, f23
  fctid f4, f0
  mffs f12
  blr
  #_ REGISTER_OUT f1 0x0000000000000002
  #_ REGISTER_OUT f11 0x0000000000000001
  #_ REGISTER_OUT f2 0x0000000000000003
  #_ REGISTER_OUT f3 0x0000000000000002
  #_ REGISTER_OUT f4 0x0000000000000003
  #_ REGISTER_OUT f12 0x0000000000000000

# Negative values under round toward -inf / +inf.
test_im2_fctid_negative_modes:
  #_ REGISTER_IN f0 0xC006000000000000
  #_ REGISTER_IN f20 0x0000000000000003
  #_ REGISTER_IN f21 0x0000000000000002
  #_ REGISTER_IN f23 0x0000000000000000
  mtfsf 0xff, f20
  fctid f1, f0
  mtfsf 0xff, f21
  fctid f2, f0
  mtfsf 0xff, f23
  fctidz f3, f0
  blr
  #_ REGISTER_OUT f1 0xFFFFFFFFFFFFFFFD
  #_ REGISTER_OUT f2 0xFFFFFFFFFFFFFFFE
  #_ REGISTER_OUT f3 0xFFFFFFFFFFFFFFFE
