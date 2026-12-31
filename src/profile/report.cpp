#include <profile/report.h>

#include <utility>

namespace profile {

std::vector<FunctionRow> makeReport(const Profile& profile, const CallTree::Options& options) {
    const CallTree tree(profile, options);
    return std::move(aggregate(profile, tree, Selection())->functions);   // not cancelled
}

} // namespace profile
