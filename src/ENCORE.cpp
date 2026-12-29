#include "ZouSeq.hpp"
#include "ZouSeqWidgets.hpp"
#include "ZouTraits.hpp"

// Removed in Bidoo 2.7.8 (zOu MAi's fast clock does what it did), back in 2.7.10 for its users.
// A finer grid: each step is 96 ticks and the head only
// moves on a clock, 3 x Speed ticks at a time (32 clocks a step). The engine is in
// ZouSeq.hpp (its data in ZouSeqData.hpp), the panel and menus in ZouSeqWidgets.hpp, the traits in ZouTraits.hpp.
using ENCORE = ZouSeq<EncoreTraits>;

Model *modelENCORE = createModel<ENCORE, ZouSeqWidget<ENCORE>>("ENCORE");
