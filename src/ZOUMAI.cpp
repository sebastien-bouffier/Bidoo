#include "ZouSeq.hpp"
#include "ZouSeqWidgets.hpp"
#include "ZouTraits.hpp"

// Two clock modes (context menu): Step, one clock a step and the playhead moving between clocks;
// Fast, 32 clocks a step (tOCAnTe's /128 output) and the head moving on clocks only.
// The engine is in ZouSeq.hpp (its data in ZouSeqData.hpp), the panel and menus in ZouSeqWidgets.hpp,
// the traits in ZouTraits.hpp.
using ZOUMAI = ZouSeq<ZouMaiTraits>;

Model *modelZOUMAI = createModel<ZOUMAI, ZouSeqWidget<ZOUMAI>>("ZOUMAI");
