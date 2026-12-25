#pragma once

// The scenario broker's last look at an ExecutionReport before it is sent
// (M1.1, contract section 10). The ledger built the report; this checks it
// independently of how it was built: the fields FIX 4.4 requires for its
// ExecType are there, the quantities and the status tell one story, and the
// report has a FIX form. A report that fails is not sent, and the run ends
// as an ERROR: a broker that would put a wrong report on the wire has no
// verdict to give.

#include "faulthex/model/order.hpp"

#include <string>
#include <vector>

namespace faulthex::serve {

/// Every rule the report breaks, one sentence each; empty if it may be sent.
[[nodiscard]] std::vector<std::string> pre_send_violations(const model::ExecutionReport &report);

} // namespace faulthex::serve
