/*
 * The voice bank's vocabulary: the ONE list both the firmware and tools/make_voice_bank.py read.
 * Each entry is X(enum suffix, clip name, text given to the speech synthesiser). The tool parses
 * this file, so keep one entry per line in exactly this form. Order is the clip id; the bank
 * carries a CRC of the clip names, so a bank made from a different list is refused, never played.
 * Changing anything here means regenerating voice/voice_bank.bin. Append new clips at the end: the
 * generator keeps every clip whose name and text are unchanged, so the voice does not change.
 * voice_compose.c relies on the order within each run: the weekdays from Sunday, the months from
 * January, the ordinals from first.
 */
#pragma once

#define VOICE_VOCAB(X)                                         \
    X(ZERO,          "zero",          "zero.")                 \
    X(ONE,           "one",           "one.")                  \
    X(TWO,           "two",           "two.")                  \
    X(THREE,         "three",         "three.")                \
    X(FOUR,          "four",          "four.")                 \
    X(FIVE,          "five",          "five.")                 \
    X(SIX,           "six",           "six.")                  \
    X(SEVEN,         "seven",         "seven.")                \
    X(EIGHT,         "eight",         "eight.")                \
    X(NINE,          "nine",          "nine.")                 \
    X(TEN,           "ten",           "ten.")                  \
    X(ELEVEN,        "eleven",        "eleven.")               \
    X(TWELVE,        "twelve",        "twelve.")               \
    X(THIRTEEN,      "thirteen",      "thirteen.")             \
    X(FOURTEEN,      "fourteen",      "fourteen.")             \
    X(FIFTEEN,       "fifteen",       "fifteen.")              \
    X(SIXTEEN,       "sixteen",       "sixteen.")              \
    X(SEVENTEEN,     "seventeen",     "seventeen.")            \
    X(EIGHTEEN,      "eighteen",      "eighteen.")             \
    X(NINETEEN,      "nineteen",      "nineteen.")             \
    X(TWENTY,        "twenty",        "twenty.")               \
    X(THIRTY,        "thirty",        "thirty.")               \
    X(FORTY,         "forty",         "forty.")                \
    X(FIFTY,         "fifty",         "fifty.")                \
    X(SIXTY,         "sixty",         "sixty.")                \
    X(SEVENTY,       "seventy",       "seventy.")              \
    X(EIGHTY,        "eighty",        "eighty.")               \
    X(NINETY,        "ninety",        "ninety.")               \
    X(HUNDRED,       "hundred",       "hundred.")              \
    X(MINUS,         "minus",         "minus.")                \
    X(CLEAR,         "clear",         "clear.")                \
    X(PARTLY_CLOUDY, "partly_cloudy", "partly cloudy.")        \
    X(CLOUDY,        "cloudy",        "cloudy.")               \
    X(RAIN,          "rain",          "rain.")                 \
    X(SNOW,          "snow",          "snow.")                 \
    X(THUNDERSTORM,  "thunderstorm",  "thunderstorm.")         \
    X(FOG,           "fog",           "fog.")                  \
    X(FREEZING_RAIN, "freezing_rain", "freezing rain.")        \
    X(CURRENTLY,     "currently",     "currently,")            \
    X(DEGREES,       "degrees",       "degrees.")              \
    X(DEGREE,        "degree",        "degree.")               \
    X(AND,           "and",           "and")                   \
    X(TODAYS_HIGH,   "todays_high",   "today's high,")         \
    X(LOW,           "low",           "low,")                  \
    X(NOT_AVAILABLE, "not_available", "weather is not available.") \
    X(THE_TIME_IS_CURRENTLY,    "the_time_is_currently",    "the time is currently,")    \
    X(ON,            "on",            "on")                    \
    X(THE,           "the",           "the")                   \
    X(OF,            "of",            "of")                    \
    X(A_M,           "a_m",           "a.m.")                  \
    X(P_M,           "p_m",           "p.m.")                  \
    X(OCLOCK,        "oclock",        "o'clock.")              \
    X(OH,            "oh",            "oh")                    \
    X(SUNDAY,        "sunday",        "Sunday,")               \
    X(MONDAY,        "monday",        "Monday,")               \
    X(TUESDAY,       "tuesday",       "Tuesday,")              \
    X(WEDNESDAY,     "wednesday",     "Wednesday,")            \
    X(THURSDAY,      "thursday",      "Thursday,")             \
    X(FRIDAY,        "friday",        "Friday,")               \
    X(SATURDAY,      "saturday",      "Saturday,")             \
    X(JANUARY,       "january",       "January.")              \
    X(FEBRUARY,      "february",      "February.")             \
    X(MARCH,         "march",         "March.")                \
    X(APRIL,         "april",         "April.")                \
    X(MAY,           "may",           "May,")                  \
    X(JUNE,          "june",          "June.")                 \
    X(JULY,          "july",          "July.")                 \
    X(AUGUST,        "august",        "August.")               \
    X(SEPTEMBER,     "september",     "September.")            \
    X(OCTOBER,       "october",       "October.")              \
    X(NOVEMBER,      "november",      "November.")             \
    X(DECEMBER,      "december",      "December.")             \
    X(FIRST,         "first",         "first.")                \
    X(SECOND,        "second",        "second.")               \
    X(THIRD,         "third",         "third.")                \
    X(FOURTH,        "fourth",        "fourth.")               \
    X(FIFTH,         "fifth",         "fifth.")                \
    X(SIXTH,         "sixth",         "sixth.")                \
    X(SEVENTH,       "seventh",       "seventh.")              \
    X(EIGHTH,        "eighth",        "eighth.")               \
    X(NINTH,         "ninth",         "ninth.")                \
    X(TENTH,         "tenth",         "tenth.")                \
    X(ELEVENTH,      "eleventh",      "eleventh.")             \
    X(TWELFTH,       "twelfth",       "twelfth.")              \
    X(THIRTEENTH,    "thirteenth",    "thirteenth.")           \
    X(FOURTEENTH,    "fourteenth",    "fourteenth.")           \
    X(FIFTEENTH,     "fifteenth",     "fifteenth.")            \
    X(SIXTEENTH,     "sixteenth",     "sixteenth.")            \
    X(SEVENTEENTH,   "seventeenth",   "seventeenth.")          \
    X(EIGHTEENTH,    "eighteenth",    "eighteenth.")           \
    X(NINETEENTH,    "nineteenth",    "nineteenth.")           \
    X(TWENTIETH,     "twentieth",     "twentieth.")            \
    X(TWENTY_FIRST,  "twenty_first",  "twenty-first.")         \
    X(TWENTY_SECOND, "twenty_second", "twenty-second.")        \
    X(TWENTY_THIRD,  "twenty_third",  "twenty-third.")         \
    X(TWENTY_FOURTH, "twenty_fourth", "twenty-fourth.")        \
    X(TWENTY_FIFTH,  "twenty_fifth",  "twenty-fifth.")         \
    X(TWENTY_SIXTH,  "twenty_sixth",  "twenty-sixth.")         \
    X(TWENTY_SEVENTH, "twenty_seventh", "twenty-seventh.")     \
    X(TWENTY_EIGHTH, "twenty_eighth", "twenty-eighth.")        \
    X(TWENTY_NINTH,  "twenty_ninth",  "twenty-ninth.")         \
    X(THIRTIETH,     "thirtieth",     "thirtieth.")            \
    X(THIRTY_FIRST,  "thirty_first",  "thirty-first.")         \
    X(THE_WEATHER_IS_CURRENTLY, "the_weather_is_currently", "the weather is currently,") \
    X(TONIGHTS_LOW,  "tonights_low",  "tonight's low,")        \
    X(TOMORROWS_HIGH, "tomorrows_high", "tomorrow's high,")
