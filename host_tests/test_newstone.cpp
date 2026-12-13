/**
 * @file test_newstone.cpp
 * @brief Headline tone for market_analysis combined (T160, firmware-p4/src/util/NewsTone.h)
 */

#include "util/NewsTone.h"
#include "test_framework.h"

TEST(newstone_english_whole_words) {
    CHECK_EQ(newstone::tone("Bitcoin surges to a record high"), 1);
    CHECK_EQ(newstone::tone("Stocks fell as rates rose"), -1);
    CHECK_EQ(newstone::tone("Nvidia shares tumbled after the earnings miss"), -1);
    CHECK_EQ(newstone::tone("Highlights of the meeting"), 0);  // "high" inside "highlights" is no word
    CHECK_EQ(newstone::tone("The company follows the plan"), 0);  // "low" inside "follows"
    CHECK_EQ(newstone::tone("Gold gains but risk remains"), 0);   // both: neither
}

TEST(newstone_thai_words) {
    CHECK_EQ(newstone::tone("หุ้น PTT พุ่งแรงหลังประกาศกำไร"), 1);
    CHECK_EQ(newstone::tone("ดัชนี SET ร่วงหนัก นักลงทุนกังวล"), -1);
    CHECK_EQ(newstone::tone("ประชุมผู้ถือหุ้นวันนี้"), 0);
}
