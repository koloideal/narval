#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/hardware/nfc_service.h>
#include <narval/storage/virtual_filesystem.h>

// crypto1 host-side port validation.
//
// Vector provenance: an independent python transliteration of
// lib/nfc/helpers/crypto1.c (written straight from the firmware source, not
// from the narval port) generated the expected constants embedded below.
// Roundtrip and ABI-shape tests complement the known-answer vectors.
//
// ABI facts under test (verified against compiled firmware code before
// implementation — see nfc_service.cpp file header):
// - crypto1_init/encrypt_reader_nonce take the u64 key in r2:r3, r1 unused;
// - crypto1_decrypt_nt_enc takes the 6-byte MfClassicKey by value packed
//   little-endian into r2 (bytes 0..3) and the low half of r3 (bytes 4..5);
// - encrypt_reader_nonce args 3..7 travel on the guest stack at [sp+0..16].

namespace {

struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::GuestWorkQueue work_queue;
    narval::HandleTable handles;
    narval::ApiDispatcher dispatcher;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;

    Fixture() {
        (void)memory.map(
            narval::GuestPtr{0x30000000}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write,
            "stack");
        cpu.sp = 0x30000000;
    }

    std::uint32_t invoke(const char* name, std::initializer_list<std::uint32_t> args) {
        cpu.r = {0};
        std::size_t i = 0;
        for(std::uint32_t a : args) cpu.r[i++] = a;
        placement.name = name;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_TRUE(handler != nullptr);
        if(handler == nullptr) return 0xffffffffu;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }

    // Args beyond r0-r3 travel on the guest stack per AAPCS: arg32(4+n)
    // reads [sp + 4n].
    std::uint32_t invoke_with_stack(
        const char* name,
        std::initializer_list<std::uint32_t> reg_args,
        std::initializer_list<std::uint32_t> stack_args) {
        std::size_t i = 0;
        for(std::uint32_t a : stack_args) {
            const std::uint32_t addr = cpu.sp + static_cast<std::uint32_t>(i * 4);
            const std::byte raw[4] = {
                static_cast<std::byte>(a & 0xffu),
                static_cast<std::byte>((a >> 8u) & 0xffu),
                static_cast<std::byte>((a >> 16u) & 0xffu),
                static_cast<std::byte>((a >> 24u) & 0xffu),
            };
            auto written = memory.write(narval::GuestPtr{addr}, std::span<const std::byte>(raw, 4));
            EXPECT_TRUE(written.has_value());
            ++i;
        }
        return invoke(name, reg_args);
    }

    void write_bytes(std::uint32_t addr, const std::vector<std::uint8_t>& data) {
        std::vector<std::byte> raw(data.size());
        for(std::size_t i = 0; i < data.size(); ++i) raw[i] = static_cast<std::byte>(data[i]);
        auto written = memory.write(narval::GuestPtr{addr}, raw);
        EXPECT_TRUE(written.has_value());
    }

    std::uint8_t read_u8(std::uint32_t addr) {
        auto bytes = memory.read(narval::GuestPtr{addr}, 1);
        EXPECT_TRUE(bytes.has_value());
        return bytes ? static_cast<std::uint8_t>(bytes.value()[0]) : 0;
    }
};

struct Services {
    std::optional<narval::GuestHeap> heap;
    std::optional<narval::VirtualFilesystem> vfs;
    std::optional<narval::FuriService> furi;
    std::optional<narval::NfcService> nfc;

    Services(Fixture& f) {
        auto created = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 256 * 1024);
        if(created) heap.emplace(std::move(created.value()));
        vfs.emplace(std::filesystem::temp_directory_path() / "narval-test-crypto1");
        furi.emplace(f.handles, heap.value(), f.work_queue);
        nfc.emplace(f.handles, heap.value(), vfs.value(), f.work_queue);
    }
};

void register_services(Fixture& f, Services& s) {
    ASSERT_TRUE(s.furi->register_handlers(f.dispatcher).has_value());
    ASSERT_TRUE(s.nfc->register_handlers(f.dispatcher).has_value());
}

// crypto1_init through the ABI-exact register layout: r0=handle, r1=unused
// (garbage on purpose — a wrong implementation reading r1 as key-low fails
// this test), r2=key low, r3=key high.
void init_key(Fixture& f, std::uint32_t crypto, std::uint64_t key) {
    f.invoke(
        "crypto1_init",
        {crypto, 0xdeadbeefu, static_cast<std::uint32_t>(key & 0xffffffffu),
         static_cast<std::uint32_t>(key >> 32u)});
}

} // namespace

TEST(NfcCrypto1Test, InitLoadsKeyBitsIntoOddEvenState) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);

    init_key(f, crypto, 0xFFFFFFFFFFFFull);
    auto object = f.handles.get<narval::NfcService::Crypto1Object>(crypto);
    ASSERT_TRUE(object != nullptr);
    // All key bits set: both halves accumulate 24 ones.
    EXPECT_EQ(object->odd, 0xffffffu);
    EXPECT_EQ(object->even, 0xffffffu);

    init_key(f, crypto, 0xA0A1A2A3A4A5ull);
    EXPECT_EQ(object->odd, 0x33bb33u);
    EXPECT_EQ(object->even, 0x08084cu);

    f.invoke("crypto1_reset", {crypto});
    EXPECT_EQ(object->odd, 0u);
    EXPECT_EQ(object->even, 0u);
}

TEST(NfcCrypto1Test, WordSteppingMatchesReferenceVectors) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);
    init_key(f, crypto, 0xFFFFFFFFFFFFull);

    // Chained crypto1_word(c, 0, 0) — python reference:
    // 0xff3fe936, 0xdbd948eb, 0x6843f747, 0x3fe1572f.
    const std::uint32_t expected[] = {0xff3fe936u, 0xdbd948ebu, 0x6843f747u, 0x3fe1572fu};
    for(std::uint32_t want : expected) {
        EXPECT_EQ(f.invoke("crypto1_word", {crypto, 0, 0}), want);
    }
}

TEST(NfcCrypto1Test, ByteSteppingMatchesReferenceVectors) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);
    init_key(f, crypto, 0xA0A1A2A3A4A5ull);

    // crypto1_byte(c, 0, 0) chained — python reference:
    // 0x70 0xfd 0xea 0x9d 0xf5 0xd1 0x8f 0x5c.
    const std::uint32_t expected[] = {0x70, 0xfd, 0xea, 0x9d, 0xf5, 0xd1, 0x8f, 0x5c};
    for(std::uint32_t want : expected) {
        EXPECT_EQ(f.invoke("crypto1_byte", {crypto, 0, 0}), want);
    }
}

TEST(NfcCrypto1Test, PrngSuccessorMatchesReferenceVectors) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    EXPECT_EQ(f.invoke("crypto1_prng_successor", {1, 1}), 0x00008000u);
    EXPECT_EQ(f.invoke("crypto1_prng_successor", {0x12345678u, 32}), 0x8b92ec40u);
    EXPECT_EQ(f.invoke("crypto1_prng_successor", {0xdeadbeefu, 64}), 0x40bf8252u);
    EXPECT_EQ(f.invoke("crypto1_prng_successor", {0, 16}), 0u);
}

TEST(NfcCrypto1Test, WeakPrngNonceDetection) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    // 0xf53f091e satisfies the 16-bit LFSR fold — python reference scan.
    EXPECT_EQ(f.invoke("crypto1_is_weak_prng_nonce", {0xf53f091eu}), 1u);
    // Zero is explicitly non-weak in the firmware; the rest are random.
    EXPECT_EQ(f.invoke("crypto1_is_weak_prng_nonce", {0u}), 0u);
    EXPECT_EQ(f.invoke("crypto1_is_weak_prng_nonce", {1u}), 0u);
    EXPECT_EQ(f.invoke("crypto1_is_weak_prng_nonce", {0x12345678u}), 0u);
    EXPECT_EQ(f.invoke("crypto1_is_weak_prng_nonce", {0xffffffffu}), 0u);
}

TEST(NfcCrypto1Test, RollbackWordMatchesReferenceVector) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);
    init_key(f, crypto, 0xFFFFFFFFFFFFull);
    const std::uint32_t in = 0x12345678u ^ 0xcafe0000u;
    f.invoke("crypto1_word", {crypto, in, 1});
    // python reference: 0xffbf96b7.
    EXPECT_EQ(f.invoke("crypto1_lfsr_rollback_word", {crypto, in, 1}), 0xffbf96b7u);
}

TEST(NfcCrypto1Test, DecryptNtEncReadsByValueKeyFromPackedRegisters) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    // Key ff ff ff ff ff ff passed by value: bytes 0..3 in r2 little-endian,
    // bytes 4..5 in the low half of r3. python reference output 0xaa733b93.
    EXPECT_EQ(
        f.invoke("crypto1_decrypt_nt_enc", {0x11223344u, 0x552cf02fu, 0xffffffffu, 0x0000ffffu}),
        0xaa733b93u);
    // Key a0 a1 a2 a3 a4 a5: r2 = a3a2a1a0, r3 low half = a5a4.
    EXPECT_EQ(
        f.invoke("crypto1_decrypt_nt_enc", {0xdeadbeefu, 0x42450268u, 0xa3a2a1a0u, 0x0000a5a4u}),
        0x1234c2a2u);
}

TEST(NfcCrypto1Test, NonceParityMatchPositiveAndNegative) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    // Constructed positive case: par bits derived to match nt/ks exactly.
    EXPECT_EQ(
        f.invoke("crypto1_nonce_matches_encrypted_parity_bits", {0xaabbcc00u, 0x00c0ffeeu, 0x4u}), 1u);
    // Flipping any consulted bit (3/2/1) breaks the match. (Bit 0 is never
    // consulted by the firmware formula — flipping it alone proves nothing.)
    EXPECT_EQ(
        f.invoke("crypto1_nonce_matches_encrypted_parity_bits", {0xaabbcc00u, 0x00c0ffeeu, 0xcu}), 0u);
    EXPECT_EQ(
        f.invoke("crypto1_nonce_matches_encrypted_parity_bits", {0xaabbcc00u, 0x00c0ffeeu, 0x0u}), 0u);
    EXPECT_EQ(
        f.invoke("crypto1_nonce_matches_encrypted_parity_bits", {0xaabbcc00u, 0x00c0ffeeu, 0x6u}), 0u);
}

TEST(NfcCrypto1Test, EncryptProducesReferenceCiphertextAndParity) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);
    init_key(f, crypto, 0xFFFFFFFFFFFFull);

    const std::uint32_t plain = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t encrypted = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(plain, 0u);
    ASSERT_NE(encrypted, 0u);
    // plaintext de ad be ef via copy_bytes from guest memory.
    const std::uint32_t data_addr = 0x20010000;
    f.write_bytes(data_addr, {0xde, 0xad, 0xbe, 0xef});
    f.invoke("bit_buffer_copy_bytes", {plain, data_addr, 4});

    // keystream = NULL — pure keystream-xor encryption.
    f.invoke("crypto1_encrypt", {crypto, 0, plain, encrypted});

    auto out = f.handles.get<narval::FuriService::BitBufferObject>(encrypted);
    ASSERT_TRUE(out != nullptr);
    ASSERT_EQ(out->bytes.size(), 4u);
    // python reference: ciphertext 21 92 57 d9, parity bits 0 1 1 1.
    const std::uint8_t want_bytes[] = {0x21, 0x92, 0x57, 0xd9};
    const std::uint8_t want_parity[] = {0, 1, 1, 1};
    for(std::size_t i = 0; i < 4; ++i) {
        EXPECT_EQ(out->bytes[i], want_bytes[i]) << "byte " << i;
        EXPECT_EQ(out->parity[i], want_parity[i]) << "parity " << i;
    }
    EXPECT_EQ(out->size_bits, 32u);
}

TEST(NfcCrypto1Test, EncryptThenDecryptRoundtripsPlaintext) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto_enc = f.invoke("crypto1_alloc", {});
    const std::uint32_t crypto_dec = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto_enc, 0u);
    ASSERT_NE(crypto_dec, 0u);
    // Identical initial states: both sides of the wire key the same cipher.
    init_key(f, crypto_enc, 0xA0A1A2A3A4A5ull);
    init_key(f, crypto_dec, 0xA0A1A2A3A4A5ull);

    const std::uint32_t plain = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t encrypted = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t decrypted = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t data_addr = 0x20010000;
    f.write_bytes(data_addr, {0x60, 0x03, 0xf5, 0x7b});
    f.invoke("bit_buffer_copy_bytes", {plain, data_addr, 4});

    f.invoke("crypto1_encrypt", {crypto_enc, 0, plain, encrypted});
    f.invoke("crypto1_decrypt", {crypto_dec, encrypted, decrypted});

    auto out = f.handles.get<narval::FuriService::BitBufferObject>(decrypted);
    ASSERT_TRUE(out != nullptr);
    ASSERT_EQ(out->bytes.size(), 4u);
    EXPECT_EQ(out->bytes[0], 0x60);
    EXPECT_EQ(out->bytes[1], 0x03);
    EXPECT_EQ(out->bytes[2], 0xf5);
    EXPECT_EQ(out->bytes[3], 0x7b);
}

TEST(NfcCrypto1Test, DecryptHandlesFourBitAckFrames) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    // The mifare ACK frame is 4 bits — the firmware decrypt hardcodes exactly
    // bits 0..3 in the sub-byte path. Build a 4-bit buffer and confirm the
    // decrypt runs the sub-byte path and the size survives in bits.
    const std::uint32_t crypto_enc = f.invoke("crypto1_alloc", {});
    const std::uint32_t crypto_dec = f.invoke("crypto1_alloc", {});
    init_key(f, crypto_enc, 0xFFFFFFFFFFFFull);
    init_key(f, crypto_dec, 0xFFFFFFFFFFFFull);

    const std::uint32_t plain = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t encrypted = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t decrypted = f.invoke("bit_buffer_alloc", {64});
    // ACK = 0xa, low nibble — build through append_bit (lsb-first per
    // firmware bit ordering): 0xa = bits 1010 -> b0=0 b1=1 b2=0 b3=1.
    for(std::uint32_t bit : {0u, 1u, 0u, 1u}) {
        f.invoke("bit_buffer_append_bit", {plain, bit});
    }
    EXPECT_EQ(f.invoke("bit_buffer_get_size", {plain}), 4u);
    EXPECT_EQ(f.invoke("bit_buffer_has_partial_byte", {plain}), 1u);

    f.invoke("crypto1_encrypt", {crypto_enc, 0, plain, encrypted});
    f.invoke("crypto1_decrypt", {crypto_dec, encrypted, decrypted});

    auto out = f.handles.get<narval::FuriService::BitBufferObject>(decrypted);
    ASSERT_TRUE(out != nullptr);
    EXPECT_EQ(out->size_bits, 4u);
    ASSERT_FALSE(out->bytes.empty());
    EXPECT_EQ(out->bytes[0] & 0x0fu, 0x0au);
}

TEST(NfcCrypto1Test, EncryptReaderNonceMatchesReferenceVectorPlain) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);
    const std::uint32_t out = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(out, 0u);

    const std::uint32_t nt_addr = 0x20010000;
    const std::uint32_t nr_addr = 0x20010010;
    f.write_bytes(nt_addr, {0x12, 0x34, 0x56, 0x78});
    f.write_bytes(nr_addr, {0xaa, 0xbb, 0xcc, 0xdd});

    // key 0xFFFFFFFFFFFF: r2=lo r3=hi; stack args cuid/nt/nr/out/is_nested.
    f.invoke_with_stack(
        "crypto1_encrypt_reader_nonce",
        {crypto, 0xdeadbeefu, 0xffffffffu, 0x0000ffffu},
        {0x11223344u, nt_addr, nr_addr, out, 0u});

    auto buffer = f.handles.get<narval::FuriService::BitBufferObject>(out);
    ASSERT_TRUE(buffer != nullptr);
    ASSERT_EQ(buffer->bytes.size(), 8u);
    // python reference, plain (non-nested) auth:
    // bytes 1c 4c 44 a6 9e 7e dc 78, parity 0 1 0 0 0 0 1 1.
    const std::uint8_t want_bytes[] = {0x1c, 0x4c, 0x44, 0xa6, 0x9e, 0x7e, 0xdc, 0x78};
    const std::uint8_t want_parity[] = {0, 1, 0, 0, 0, 0, 1, 1};
    for(std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(buffer->bytes[i], want_bytes[i]) << "byte " << i;
        EXPECT_EQ(buffer->parity[i], want_parity[i]) << "parity " << i;
    }
    // nr writeback: encrypted first half lands back in the caller's array.
    EXPECT_EQ(f.read_u8(nr_addr + 0), 0x1c);
    EXPECT_EQ(f.read_u8(nr_addr + 1), 0x4c);
    EXPECT_EQ(f.read_u8(nr_addr + 2), 0x44);
    EXPECT_EQ(f.read_u8(nr_addr + 3), 0xa6);
}

TEST(NfcCrypto1Test, EncryptReaderNonceMatchesReferenceVectorNested) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t crypto = f.invoke("crypto1_alloc", {});
    ASSERT_NE(crypto, 0u);
    const std::uint32_t out = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(out, 0u);

    const std::uint32_t nt_addr = 0x20010000;
    const std::uint32_t nr_addr = 0x20010010;
    f.write_bytes(nt_addr, {0xde, 0xad, 0xbe, 0xef});
    f.write_bytes(nr_addr, {0x11, 0x22, 0x33, 0x44});

    // key 0xA0A1A2A3A4A5 (lo=0xA2A3A4A5 hi=0x0000A0A1), nested auth
    // (is_nested=1 in the last stack slot).
    f.invoke_with_stack(
        "crypto1_encrypt_reader_nonce",
        {crypto, 0u, 0xa2a3a4a5u, 0x0000a0a1u},
        {0x01020304u, nt_addr, nr_addr, out, 1u});

    auto buffer = f.handles.get<narval::FuriService::BitBufferObject>(out);
    ASSERT_TRUE(buffer != nullptr);
    ASSERT_EQ(buffer->bytes.size(), 8u);
    // python reference, nested auth:
    // bytes c2 b1 54 f6 d5 f5 d0 22, parity 0 0 1 0 0 0 0 1.
    const std::uint8_t want_bytes[] = {0xc2, 0xb1, 0x54, 0xf6, 0xd5, 0xf5, 0xd0, 0x22};
    const std::uint8_t want_parity[] = {0, 0, 1, 0, 0, 0, 0, 1};
    for(std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(buffer->bytes[i], want_bytes[i]) << "byte " << i;
        EXPECT_EQ(buffer->parity[i], want_parity[i]) << "parity " << i;
    }
    EXPECT_EQ(f.read_u8(nr_addr + 0), 0xc2);
    EXPECT_EQ(f.read_u8(nr_addr + 3), 0xf6);
}

TEST(NfcCrypto1Test, BitBufferIndexedSetByteDoesNotAppend) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t buf = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(buf, 0u);
    f.invoke("bit_buffer_append_byte", {buf, 0xaa});
    f.invoke("bit_buffer_append_byte", {buf, 0xbb});
    // set_byte(buf, index, byte): index FIRST — overwriting, never appending.
    f.invoke("bit_buffer_set_byte", {buf, 0, 0x42});
    auto object = f.handles.get<narval::FuriService::BitBufferObject>(buf);
    ASSERT_TRUE(object != nullptr);
    ASSERT_EQ(object->bytes.size(), 2u);
    EXPECT_EQ(object->bytes[0], 0x42);
    EXPECT_EQ(object->bytes[1], 0xbb);
    EXPECT_EQ(f.invoke("bit_buffer_get_byte", {buf, 0}), 0x42u);
}

TEST(NfcCrypto1Test, BitBufferBitLevelOpsFollowFirmwareSemantics) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t buf = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(buf, 0u);
    EXPECT_EQ(f.invoke("bit_buffer_get_capacity_bytes", {buf}), 64u);

    // append_bit accumulates lsb-first inside the byte.
    for(std::uint32_t bit : {1u, 0u, 1u, 1u}) {
        f.invoke("bit_buffer_append_bit", {buf, bit});
    }
    EXPECT_EQ(f.invoke("bit_buffer_get_size", {buf}), 4u);
    EXPECT_EQ(f.invoke("bit_buffer_get_size_bytes", {buf}), 1u); // ceil
    EXPECT_EQ(f.invoke("bit_buffer_has_partial_byte", {buf}), 1u);
    EXPECT_EQ(f.invoke("bit_buffer_get_byte", {buf, 0}), 0x0du); // bits 1011 lsb-first

    // set_size in bits resizes zero-filled.
    f.invoke("bit_buffer_set_size", {buf, 16});
    EXPECT_EQ(f.invoke("bit_buffer_get_size", {buf}), 16u);
    EXPECT_EQ(f.invoke("bit_buffer_has_partial_byte", {buf}), 0u);
    auto object = f.handles.get<narval::FuriService::BitBufferObject>(buf);
    ASSERT_TRUE(object != nullptr);
    ASSERT_EQ(object->bytes.size(), 2u);
    EXPECT_EQ(object->bytes[1], 0u);

    // starts_with_byte.
    EXPECT_EQ(f.invoke("bit_buffer_starts_with_byte", {buf, 0x0d}), 1u);
    EXPECT_EQ(f.invoke("bit_buffer_starts_with_byte", {buf, 0x0e}), 0u);
}

TEST(NfcCrypto1Test, BitBufferCopyVariantsAndByteFromBit) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t src = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t dst = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t data_addr = 0x20010000;
    f.write_bytes(data_addr, {0x11, 0x22, 0x33, 0x44});
    f.invoke("bit_buffer_copy_bytes", {src, data_addr, 4});
    EXPECT_EQ(f.invoke("bit_buffer_get_size_bytes", {src}), 4u);

    // copy_left(dst, src, 3) — first three bytes.
    f.invoke("bit_buffer_copy_left", {dst, src, 3});
    auto object = f.handles.get<narval::FuriService::BitBufferObject>(dst);
    ASSERT_TRUE(object != nullptr);
    ASSERT_EQ(object->bytes.size(), 3u);
    EXPECT_EQ(object->bytes[0], 0x11);
    EXPECT_EQ(object->bytes[2], 0x33);

    // copy_right(dst, src, 2) — tail from index two.
    f.invoke("bit_buffer_copy_right", {dst, src, 2});
    ASSERT_EQ(object->bytes.size(), 2u);
    EXPECT_EQ(object->bytes[0], 0x33);
    EXPECT_EQ(object->bytes[1], 0x44);

    // get_byte_from_bit reads across the byte seam: bits 4..11 of 11 22.
    f.invoke("bit_buffer_copy_bytes", {src, data_addr, 4});
    // data[0]=0x11 >> 4 = 0x01; data[1]=0x22 << 4 = 0x20 truncated -> 0x20.
    EXPECT_EQ(f.invoke("bit_buffer_get_byte_from_bit", {src, 4}), 0x21u);
    // aligned read equals the plain byte.
    EXPECT_EQ(f.invoke("bit_buffer_get_byte_from_bit", {src, 8}), 0x22u);
}

TEST(NfcCrypto1Test, Iso14443CrcAppendCheckTrimRoundtrip) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t buf = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(buf, 0u);
    // AUTH-A block 0: the real-world wire frame is 60 00 f5 7b — crc 0x7bf5
    // appended little-endian. Vector provenance: python transliteration,
    // independently confirmed by published mifare auth traces.
    const std::uint32_t data_addr = 0x20010000;
    f.write_bytes(data_addr, {0x60, 0x00});
    f.invoke("bit_buffer_copy_bytes", {buf, data_addr, 2});
    f.invoke("iso14443_crc_append", {0, buf}); // Iso14443CrcTypeA = 0

    auto object = f.handles.get<narval::FuriService::BitBufferObject>(buf);
    ASSERT_TRUE(object != nullptr);
    ASSERT_EQ(object->bytes.size(), 4u);
    EXPECT_EQ(object->bytes[2], 0xf5);
    EXPECT_EQ(object->bytes[3], 0x7b);

    EXPECT_EQ(f.invoke("iso14443_crc_check", {0, buf}), 1u);
    // Corrupting a payload byte breaks the check.
    f.invoke("bit_buffer_set_byte", {buf, 0, 0x61});
    EXPECT_EQ(f.invoke("iso14443_crc_check", {0, buf}), 0u);
    f.invoke("bit_buffer_set_byte", {buf, 0, 0x60});

    // trim drops the crc again.
    f.invoke("iso14443_crc_trim", {buf});
    ASSERT_EQ(object->bytes.size(), 2u);
    EXPECT_EQ(object->size_bits, 16u);
}

TEST(NfcCrypto1Test, BitLibConversionsFollowFirmwareSemantics) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t data_addr = 0x20010000;
    f.write_bytes(data_addr, {0xde, 0xad, 0xbe, 0xef});
    // bytes_to_num_be: returns u64 in r0:r1 — r0 is the low word.
    EXPECT_EQ(f.invoke("bit_lib_bytes_to_num_be", {data_addr, 4}), 0xdeadbeefu);
    EXPECT_EQ(f.cpu.r[1], 0u);
    EXPECT_EQ(f.invoke("bit_lib_bytes_to_num_le", {data_addr, 4}), 0xefbeaddeu);

    // num_to_bytes_be: u64 value in r0:r1, len in r2, dest in r3.
    const std::uint32_t out_addr = 0x20010010;
    f.invoke("bit_lib_num_to_bytes_be", {0xa2a3a4a5u, 0x0000a0a1u, 6, out_addr});
    for(std::size_t i = 0; i < 6; ++i) {
        const std::uint8_t want[] = {0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5};
        EXPECT_EQ(f.read_u8(out_addr + i), want[i]) << "byte " << i;
    }
    f.invoke("bit_lib_num_to_bytes_le", {0xdeadbeefu, 0u, 4, out_addr});
    EXPECT_EQ(f.read_u8(out_addr + 0), 0xef);
    EXPECT_EQ(f.read_u8(out_addr + 3), 0xde);
}

TEST(NfcCrypto1Test, NfcUtilParityHelpers) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    // even_parity8 = XOR fold of bits: 0xaa (4 ones) -> 0, 0xab (5) -> 1.
    EXPECT_EQ(f.invoke("nfc_util_even_parity8", {0xaa}), 0u);
    EXPECT_EQ(f.invoke("nfc_util_even_parity8", {0xab}), 1u);
    EXPECT_EQ(f.invoke("nfc_util_odd_parity8", {0xaa}), 1u);
    EXPECT_EQ(f.invoke("nfc_util_odd_parity8", {0xab}), 0u);
    EXPECT_EQ(f.invoke("nfc_util_even_parity32", {0xffffffffu}), 0u); // 32 ones
    EXPECT_EQ(f.invoke("nfc_util_even_parity32", {0xfffffffeu}), 1u); // 31 ones

    // nfc_util_odd_parity packs MSB-first: src bytes 00 00 -> odd parity 1,1
    // -> first two output bits set: 0b11000000 = 0xc0.
    const std::uint32_t src = 0x20010000;
    const std::uint32_t dst = 0x20010010;
    f.write_bytes(src, {0x00, 0x00});
    f.write_bytes(dst, {0x00});
    f.invoke("nfc_util_odd_parity", {src, dst, 2});
    EXPECT_EQ(f.read_u8(dst), 0xc0u);
}

TEST(NfcCrypto1Test, BitBufferGetDataAndParityExposeGuestMemoryMirrors) {
    Fixture f;
    Services s(f);
    register_services(f, s);

    const std::uint32_t buf = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(buf, 0u);
    f.invoke("bit_buffer_append_byte", {buf, 0x5a});
    f.invoke("bit_buffer_append_byte", {buf, 0xa5});

    // get_data returns a stable guest pointer whose content tracks the host
    // object — mf_classic_poller reads nr/ar straight out of it.
    const std::uint32_t data_ptr = f.invoke("bit_buffer_get_data", {buf});
    ASSERT_NE(data_ptr, 0u);
    EXPECT_EQ(f.read_u8(data_ptr + 0), 0x5a);
    EXPECT_EQ(f.read_u8(data_ptr + 1), 0xa5);

    // Mutate through the API; the mirror must follow without re-calling.
    f.invoke("bit_buffer_set_byte", {buf, 0, 0x42});
    EXPECT_EQ(f.read_u8(data_ptr + 0), 0x42);

    // Parity packing: set_byte_with_parity(buf, 1, v, 1) lands at bit 1 of
    // parity byte 0 (firmware packing: bit index%8 of parity[index/8]).
    const std::uint32_t buf2 = f.invoke("bit_buffer_alloc", {64});
    f.invoke("bit_buffer_append_byte", {buf2, 0x00});
    f.invoke("bit_buffer_append_byte", {buf2, 0x00});
    f.invoke("bit_buffer_set_byte_with_parity", {buf2, 1, 0x11, 1});
    const std::uint32_t parity_ptr = f.invoke("bit_buffer_get_parity", {buf2});
    ASSERT_NE(parity_ptr, 0u);
    EXPECT_EQ(f.read_u8(parity_ptr), 0x02u);
}
