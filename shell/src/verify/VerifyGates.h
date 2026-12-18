#pragma once

namespace Ravel {

struct VerifyContext;

// Return false to abort main() with exit code 1 before app.exec().
bool runVerifySmoke(VerifyContext& ctx);

} // namespace Ravel
