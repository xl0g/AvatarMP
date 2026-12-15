#pragma once

#include "features/player/player_policy.h"
#include "shared/features/player/player_data.h"

#include <cstring>
#include <string>

namespace PlayerTests {
    template <typename T>
    void Put(std::string &out, T value) {
        out.append(reinterpret_cast<const char *>(&value), sizeof(T));
    }

    // An AnimationState part 0/1 payload: stance, count, then {index, size, bytes}.
    inline std::string Variables(std::initializer_list<std::pair<uint16_t, uint16_t>> records) {
        std::string out;
        Put<int32_t>(out, 1);
        Put<uint16_t>(out, static_cast<uint16_t>(records.size()));
        for (const auto &[index, size] : records) {
            Put<uint16_t>(out, index);
            Put<uint16_t>(out, size);
            out.append(size, '\x7');
        }
        return out;
    }
} // namespace PlayerTests

// PlayerModule's checks of what a client sends (security audit H3, H6, M5).
MODULE(player_messages, {
    using namespace AvatarMP::Features::Player::Policy;
    using AvatarMP::Shared::Entities::PlayerLook;
    using PlayerTests::Put;
    using PlayerTests::Variables;

    IT("accepts well-formed animation variables", {
        CHECK(ValidAnimation(0, Variables({})));
        CHECK(ValidAnimation(0, Variables({{0, 4}, {12, 16}})));
        CHECK(ValidAnimation(1, Variables({{1023, uint16_t(kMaxAnimationValue)}})));
    });

    IT("refuses malformed animation variables", {
        CHECK_NOT(ValidAnimation(0, std::string(5, '\0')));               // no header
        CHECK_NOT(ValidAnimation(0, Variables({{1024, 4}})));             // index past the records
        CHECK_NOT(ValidAnimation(0, Variables({{0, uint16_t(kMaxAnimationValue + 1)}})));
        std::string truncated = Variables({{0, 8}});
        truncated.pop_back();
        CHECK_NOT(ValidAnimation(0, truncated));
        CHECK_NOT(ValidAnimation(0, Variables({{0, 4}}) + "x"));          // trailing bytes
        std::string lying = Variables({{0, 4}});
        lying[4] = 2; // says two records, has one
        CHECK_NOT(ValidAnimation(0, lying));
        std::string many;
        Put<int32_t>(many, 0);
        Put<uint16_t>(many, uint16_t(kMaxAnimationRecords + 1));
        CHECK_NOT(ValidAnimation(1, many));
    });

    IT("checks the movement block's kind and size", {
        CHECK(ValidAnimation(2, std::string("\x01\x02\x00", 3)));
        CHECK(ValidAnimation(2, std::string("\x01\x07\x00", 3)));
        CHECK(ValidAnimation(2, std::string("\x01\x08\x00", 3)));
        CHECK_NOT(ValidAnimation(2, std::string("\x01\x03\x00", 3)));
        CHECK_NOT(ValidAnimation(2, std::string("\x01\x02", 2)));
        std::string big("\x01\x02", 2);
        big.append(kMaxMovementBytes, '\0');
        CHECK_NOT(ValidAnimation(2, big));
    });

    IT("checks the extra state blocks", {
        std::string blocks("\x01", 1);
        CHECK(ValidAnimation(3, blocks));
        blocks += std::string("\x05\x02\x00xy", 5);
        CHECK(ValidAnimation(3, blocks));
        CHECK_NOT(ValidAnimation(3, std::string("\x02", 1)));                  // version
        CHECK_NOT(ValidAnimation(3, std::string("\x01\x05\x03\x00xy", 6)));    // length past the end
        CHECK_NOT(ValidAnimation(3, std::string("\x01\x05\x00", 3)));          // header cut
        std::string nine("\x01", 1);
        for (int i = 0; i < 9; ++i) {
            nine += std::string("\x05\x00\x00", 3);
        }
        CHECK_NOT(ValidAnimation(3, nine));
        std::string huge("\x01\x05", 2);
        Put<uint16_t>(huge, uint16_t(kMaxExtraBlockBytes + 1));
        huge.append(kMaxExtraBlockBytes + 1, '\0');
        CHECK_NOT(ValidAnimation(3, huge));
    });

    IT("sanitizes a look from the appearance editor", {
        PlayerLook in;
        in.isMale    = 5;
        in.reserved  = 9;
        in.itemCount = 200;
        in.facial[0] = -1.0f;
        in.facial[1] = NAN;
        in.facial[2] = 0.25f;
        const PlayerLook out = SanitizedLook(in);
        EQUALS(out.known, uint8_t(1));
        EQUALS(out.isMale, uint8_t(1));
        EQUALS(out.reserved, uint8_t(0));
        EQUALS(out.itemCount, uint8_t(PlayerLook::kMaxItems));
        EQUALS(out.facial[0], 0.0f);
        EQUALS(out.facial[1], 0.5f);
        EQUALS(out.facial[2], 0.25f);
    });

    IT("reads looks of the current and the legacy 24-item size", {
        PlayerLook look;
        look.known     = 1;
        look.itemCount = 30;
        look.items[29][0] = 0xAB;
        PlayerLook out;
        CHECK(PlayerLook::FromBytes(&look, sizeof(look), out));
        CHECK(out == look);
        const size_t legacy = sizeof(PlayerLook) - (PlayerLook::kMaxItems - PlayerLook::kLegacyMaxItems) * 16;
        CHECK(PlayerLook::FromBytes(&look, legacy, out));
        EQUALS(out.itemCount, uint8_t(0)); // 30 items cannot be in a 24-item look
        EQUALS(out.items[29][0], uint8_t(0));
        look.itemCount = 20;
        CHECK(PlayerLook::FromBytes(&look, legacy, out));
        EQUALS(out.itemCount, uint8_t(20));
        CHECK_NOT(PlayerLook::FromBytes(&look, legacy + 1, out));
    });
})
