ASSERT(_iram_end <= 0x40820000, "code overlaps the sample memory")
ASSERT(_bss_end <= 0x40820000, "data overlaps the sample memory")
