/**
 * @file test_keyfacts.cpp
 * @brief T226: the numbers picked out of the AI's words for the floating fact box (util/KeyFacts.h)
 */

#include "test_framework.h"
#include "util/KeyFacts.h"

namespace {

std::string joined(const char* s) {
    std::string o;
    for (const keyfacts::Fact& f : keyfacts::extract(s)) o += (o.empty() ? "" : " | ") + f.text;
    return o;
}

}  // namespace

TEST(keyfacts_anticipation_reply) {
    // the S3's answer on 2026-11-20 (T225 test)
    const char* said =
        "สรุปผลคาดการณ์ทองคำย้อนหลัง 7 วันที่ผ่านมา ระบบมีการแจ้งเตือน ทั้งหมด 121 ไม้ค่ะ โดยเป็นฝั่ง SELL ทั้งหมด "
        "ผลปรากฏว่า ชนเป้าหมาย TP ไป 58 ไม้ และชนจุดตัดขาดทุน SL ไป 63 ไม้ค่ะ รวมกำไรสุทธิอยู่ที่ บวก 15.47 อาร์ "
        "คิดเป็นเงิน บวก 154 ดอลลาร์ค่ะ จากเงินต้นเริ่มต้นหนึ่งพันดอลลาร์ ค่ะ";
    const auto f = keyfacts::extract(said);
    const std::string all = joined(said);
    printf("    %s\n", all.c_str());
    CHECK(all == "7 วัน | 121 ไม้ | TP 58 ไม้ | SL 63 ไม้ | +15.47R | +$154" ||
          all == "121 ไม้ | TP 58 ไม้ | SL 63 ไม้ | +15.47R | +$154");
    bool target = false, stop = false, up = false, money = false;
    for (const auto& x : f) {
        target |= x.icon == keyfacts::Icon::Target && x.text == "TP 58 ไม้";
        stop |= x.icon == keyfacts::Icon::Stop && x.text == "SL 63 ไม้";
        up |= x.icon == keyfacts::Icon::Up && x.sign > 0;
        money |= x.icon == keyfacts::Icon::Money && x.sign > 0 && x.text == "+$154";
    }
    CHECK(target && stop && up && money);
}

TEST(keyfacts_money_and_signs) {
    CHECK(joined("ขาดทุน 13.91 ดอลลาร์") == "-$13.91");
    CHECK(joined("ยอดเงิน $1154.30 (+15.43%)") == "$1,154.30 | +15.43%");
    CHECK(joined("ถ้าชน SL เสีย 22.32 ดอลลาร์") == "SL -$22.32");
    CHECK(joined("ราคาทองลดลง 20 ดอลลาร์") == "-$20");
    CHECK(joined("ค่าไฟ 1,250 บาท") == "฿1,250");
    CHECK(joined("ดีเซล 32.94 บาทต่อลิตร") == "32.94 บาท/ลิตร");
    CHECK(joined("มูลค่า 1.5 ล้านบาท") == "฿1.5 ล้าน");
    CHECK(joined("-$13.91 ครับ") == "-$13.91");
}

TEST(keyfacts_units) {
    CHECK(joined("กรุงเทพ 29.8 องศา ฝนตก 12 มม.") == "29.8°C | 12 มม.");
    CHECK(joined("อีก 15 นาทีถึง ระยะทาง 12 กิโลเมตร") == "15 นาที | 12 กม.");
    CHECK(joined("นัดตอน 14:30 นะ") == "14:30");
    CHECK(joined("ประชุม 9.30 น. ครับ") == "09:30");
    CHECK(joined("เติมน้ำมัน 40 ลิตร") == "40 ลิตร");
}

TEST(keyfacts_skips_noise) {
    // timeframes, PM2.5, dates, years, small bare counts, zero counts
    CHECK(joined("กราฟ M15 กับ H4 และ PM2.5") == "");
    CHECK(joined("วันที่ 19/11 ปี 2026") == "");
    CHECK(joined("มี 3 เรื่อง") == "");
    CHECK(joined("หมดเวลา 0 ไม้") == "");
    CHECK(joined("ราคาทอง 3,671.30") == "3,671.30");
    CHECK(joined("ราคาทองอยู่ที่ 3671 ดอลลาร์") == "$3,671");
    CHECK(joined("เข้า SELL ที่ 3714.10 SL 3730 TP 3693.53") == "3,714.10 | SL 3,730 | TP 3,693.53");
    CHECK(joined("ได้ 154 ดอลลาร์ ย้ำ 154 ดอลลาร์") == "$154");  // once
}

TEST(keyfacts_open_text_waits_for_the_unit) {
    // the words come a few at a time while the AI talks (seen on the S3: "TP 58" and then "TP 58 ไม้")
    auto open = [](const char* s) {
        std::string o;
        for (const keyfacts::Fact& f : keyfacts::extract(s, true)) o += (o.empty() ? "" : " | ") + f.text;
        return o;
    };
    CHECK(open("ทั้งหมด 121 ไม้ ชนเป้าหมาย TP ไป 58") == "121 ไม้");
    CHECK(open("ทั้งหมด 121 ไม้ ชนเป้าหมาย TP ไป 58 ") == "121 ไม้");
    CHECK(open("ทั้งหมด 121 ไม้ ชนเป้าหมาย TP ไป 58 ไม้") == "121 ไม้ | TP 58 ไม้");
    CHECK(open("คิดเป็นเงิน บวก 154 ดอล") == "");
    CHECK(open("คิดเป็นเงิน บวก 154 ดอลลาร์") == "+$154");
    CHECK(open("รวม บวก 15.") == "");
    CHECK(open("ยอด 1.5 ล้") == "");
    CHECK(open("ราคา 3,671.30 ค่ะ") == "3,671.30");
    CHECK(joined("ทั้งหมด 121 ไม้ ชนเป้าหมาย TP ไป 58") == "121 ไม้ | TP 58");  // closed: taken as it is
}
