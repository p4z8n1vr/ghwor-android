/**
 * @file        ui/ui_fonts.h
 * @brief       The SDK dialogs' fonts, embedded from resources/fonts (internal)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text. The fonts themselves are
 *              Manrope, Unbounded, JetBrains Mono and Barlow Condensed, each under the SIL Open
 *              Font License 1.1 (resources/fonts/OFL*.txt).
 */

#pragma once

#include <cstddef>

namespace rex::ui::fonts {

// TrueType files, defined in the ui_fonts_data.cpp that src/ui/CMakeLists.txt generates.
extern const unsigned char kManropeRegular[];
extern const size_t kManropeRegularSize;
extern const unsigned char kManropeSemiBold[];
extern const size_t kManropeSemiBoldSize;
extern const unsigned char kBarlowCondensedBold[];
extern const size_t kBarlowCondensedBoldSize;
extern const unsigned char kManropeBold[];
extern const size_t kManropeBoldSize;
extern const unsigned char kUnboundedExtraBold[];
extern const size_t kUnboundedExtraBoldSize;
extern const unsigned char kJetBrainsMonoMedium[];
extern const size_t kJetBrainsMonoMediumSize;

}  // namespace rex::ui::fonts
