#include "ProfileLayout.h"

#include <cstdio>
#include <utility>

namespace codetools
{
    using profile::Profile;

    std::string shortName(const std::string& name)
    {
        // The parts between "::", but not of one inside brackets or quotes.
        std::vector<std::string> parts(1);
        std::size_t depth = 0;
        for (std::size_t i = 0; i < name.size(); ++i)
        {
            const char c = name[i];
            const bool operatorName = parts.back() == "operator" || parts.back() == "operator<" || parts.back() == "operator>" || parts.back() == "operator-";
            if (depth == 0 && c == ':' && i + 1 < name.size() && name[i + 1] == ':')
            {
                parts.emplace_back();
                ++i;
                continue;
            }
            if (!operatorName && (c == '<' || c == '('))
            {
                ++depth;
            }
            if (depth == 0 || parts.back().empty() || parts.back()[0] == '<' || parts.back()[0] == '(')
            {
                parts.back() += c;   // a part that starts with a bracket is all there is: "<lambda_1a2b>", "(no name)"
            }
            if (!operatorName && (c == '>' || c == ')') && depth != 0)
            {
                --depth;
            }
        }
        const auto shown = [](const std::string& part) { return part.rfind("<lambda", 0) == 0 ? std::string("lambda") : part; };
        const std::string last = shown(parts.back());
        if (last.empty())
        {
            return name;
        }
        return last.rfind("operator", 0) == 0 && parts.size() > 1 ? shown(parts[parts.size() - 2]) + "::" + last : last;
    }

    std::vector<FlameBox> flameBoxes(const ProfileNumbers& numbers, std::uint32_t zoom, double width)
    {
        std::vector<FlameBox> boxes;
        const std::vector<profile::CallTree::Node>& nodes = numbers.tree->nodes();
        const std::vector<std::size_t>& total = numbers.totals.total;
        const std::size_t all = zoom == Profile::kNone ? numbers.totals.samples : zoom < nodes.size() ? total[zoom] : 0;
        if (all == 0 || width <= 0.0)
        {
            return boxes;
        }
        std::vector<std::uint32_t> path;   // from the zoomed one up
        for (std::uint32_t at = zoom; at != Profile::kNone; at = nodes[at].caller)
        {
            path.push_back(at);
        }
        boxes.push_back({ Profile::kNone, 0, 0.0, width, numbers.totals.samples, 0 });
        for (std::size_t i = path.size(); i-- > 0;)
        {
            boxes.push_back({ path[i], boxes.size(), 0.0, width, total[path[i]], 0 });
        }
        const double perSample = width / static_cast<double>(all);
        // Each box adds its calls behind the ones there are, so the rows stay in order.
        for (std::size_t i = boxes.size() - 1; i < boxes.size(); ++i)
        {
            const FlameBox from = boxes[i];
            if (from.merged != 0)
            {
                continue;
            }
            const std::vector<std::uint32_t>& calls = numbers.calls[from.node == Profile::kNone ? nodes.size() : from.node];
            double left = from.left;
            for (std::size_t c = 0; c < calls.size(); ++c)
            {
                const double wide = static_cast<double>(total[calls[c]]) * perSample;
                if (wide >= kNarrowestBox)
                {
                    boxes.push_back({ calls[c], from.row + 1, left, wide, total[calls[c]], 0 });
                    left += wide;
                    continue;
                }
                std::size_t rest = 0;   // all that follow are as narrow
                for (std::size_t r = c; r < calls.size(); ++r)
                {
                    rest += total[calls[r]];
                }
                if (static_cast<double>(rest) * perSample >= kNarrowestBox)
                {
                    boxes.push_back({ from.node, from.row + 1, left, static_cast<double>(rest) * perSample, rest, calls.size() - c });
                }
                break;
            }
        }
        return boxes;
    }

    std::vector<BandNode> bandsOf(const std::vector<profile::Relation>& relations, std::size_t itself, double height, double boxHeight, double gap)
    {
        std::vector<BandNode> made;
        const std::size_t room = height < boxHeight ? 0 : static_cast<std::size_t>((height + gap) / (boxHeight + gap));
        const std::size_t forFunctions = itself != 0 && room != 0 ? room - 1 : room;
        const std::size_t shown = relations.size() <= forFunctions ? relations.size() : forFunctions == 0 ? 0 : forFunctions - 1;
        if (room == 0)
        {
            return made;
        }
        BandNode rest;
        rest.kind = BandNode::Kind::Rest;
        for (std::size_t i = 0; i < relations.size(); ++i)
        {
            if (i < shown)
            {
                BandNode node;
                node.function = relations[i].function;
                node.samples = relations[i].samples;
                made.push_back(node);
            }
            else
            {
                ++rest.others;
                rest.samples += relations[i].samples;
            }
        }
        if (rest.others != 0 && forFunctions != 0)
        {
            made.push_back(rest);
        }
        if (itself != 0)
        {
            BandNode node;
            node.kind = BandNode::Kind::Itself;
            node.samples = itself;
            made.push_back(node);
        }
        std::size_t all = 0;
        for (const BandNode& node : made)
        {
            all += node.samples;
        }
        if (all == 0)
        {
            made.clear();
            return made;
        }
        const double count = static_cast<double>(made.size());
        const double spare = height - count * boxHeight - (count - 1.0) * gap;
        double top = 0.0;
        double portTop = 0.0;
        for (BandNode& node : made)
        {
            const double share = static_cast<double>(node.samples) / static_cast<double>(all);
            node.top = top;
            node.height = boxHeight + spare * share;
            node.portTop = portTop;
            node.portHeight = height * share;
            top += node.height + gap;
            portTop += node.portHeight;
        }
        return made;
    }

    std::uint64_t timeStep(std::uint64_t lengthNs, double most)
    {
        const double least = most < 1.0 ? static_cast<double>(lengthNs) : static_cast<double>(lengthNs) / most;
        for (std::uint64_t power = 1000;; power *= 10)   // no finer than a microsecond
        {
            for (const std::uint64_t step : { power, power * 2, power * 5 })
            {
                if (static_cast<double>(step) >= least || power >= 1000000000000000000u)
                {
                    return step;
                }
            }
        }
    }

    std::string timeText(std::uint64_t ns, std::uint64_t stepNs)
    {
        constexpr std::uint64_t kMs = 1000000;
        constexpr std::uint64_t kSecond = 1000 * kMs;
        const bool seconds = ns >= kSecond;
        int digits = 0;
        for (std::uint64_t unit = seconds ? kSecond : kMs; unit > stepNs && digits < 3; unit /= 10)
        {
            ++digits;
        }
        char text[48];
        std::snprintf(text, sizeof(text), "%.*f %s", digits, static_cast<double>(ns) / static_cast<double>(seconds ? kSecond : kMs), seconds ? "s" : "ms");
        return ns == 0 ? "0" : text;
    }
}
