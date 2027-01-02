#include "ProfileLayout.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <tuple>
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

    namespace
    {
        std::string lowered(std::string text)
        {
            for (char& c : text)
            {
                c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            }
            return text;
        }

        // Its folders and its name.
        std::vector<std::string> partsOf(const std::string& path)
        {
            std::vector<std::string> parts;
            std::size_t from = 0;
            while (from <= path.size())
            {
                std::size_t to = path.find_first_of("\\/", from);
                to = to == std::string::npos ? path.size() : to;
                if (to != from)
                {
                    parts.push_back(path.substr(from, to - from));
                }
                from = to + 1;
            }
            return parts;
        }

        struct Area
        {
            double left = 0.0;
            double top = 0.0;
            double width = 0.0;
            double height = 0.0;
        };

        // A squarified treemap (Bruls, Huizing, van Wijk): `sizes`, all more than 0 and best the largest first, fill `area` in rows that are
        // ended when one more would make their boxes less square.
        std::vector<Area> squarified(const std::vector<double>& sizes, Area area)
        {
            std::vector<Area> made;
            double left = 0.0;   // to place
            for (const double size : sizes)
            {
                left += size;
            }
            std::size_t from = 0;
            while (from < sizes.size())
            {
                const bool wide = area.width >= area.height;   // the row is then a column at the left
                const double side = wide ? area.height : area.width;
                const double scale = area.width * area.height / left;
                double sum = 0.0;
                double worst = 0.0;
                std::size_t to = from;
                double least = sizes[from];
                double most = sizes[from];
                while (to < sizes.size())
                {
                    const double smaller = sizes[to] < least ? sizes[to] : least;
                    const double larger = sizes[to] > most ? sizes[to] : most;
                    const double all = (sum + sizes[to]) * scale;
                    const double tall = side * side * larger * scale / (all * all);
                    const double flat = all * all / (side * side * smaller * scale);
                    const double now = tall > flat ? tall : flat;
                    if (to != from && now > worst)
                    {
                        break;
                    }
                    worst = now;
                    least = smaller;
                    most = larger;
                    sum += sizes[to];
                    ++to;
                }
                const double thick = to == sizes.size() ? (wide ? area.width : area.height) : sum * scale / side;
                double at = 0.0;
                for (std::size_t i = from; i < to; ++i)
                {
                    const double along = side * sizes[i] / sum;
                    made.push_back(wide ? Area{ area.left, area.top + at, thick, along } : Area{ area.left + at, area.top, along, thick });
                    at += along;
                }
                if (wide)
                {
                    area.left += thick;
                    area.width -= thick;
                }
                else
                {
                    area.top += thick;
                    area.height -= thick;
                }
                left -= sum;
                from = to;
            }
            return made;
        }

        struct MapLayout
        {
            const std::vector<MapNode>& tree;
            MapSize by;
            double title;
            double edge;
            std::vector<MapBox> boxes;

            double sizeOf(const MapNode& node) const { return static_cast<double>(by == MapSize::Lines ? node.lines : node.samples); }

            void place(std::size_t index, const Area& area, std::size_t depth)
            {
                const MapNode& node = tree[index];
                const std::size_t box = boxes.size();
                boxes.push_back({ node.children.empty() ? MapBox::Kind::File : MapBox::Kind::Closed, index, depth, area.left, area.top, area.width, area.height, node.files,
                                  node.lines, node.samples });
                if (node.children.empty())
                {
                    return;
                }
                const Area inside{ area.left + edge, area.top + title, area.width - 2.0 * edge, area.height - title - edge };
                if (inside.width < kSmallestMapBox || inside.height < kSmallestMapBox)
                {
                    return;
                }
                std::vector<std::size_t> children;
                for (const std::size_t child : node.children)
                {
                    if (sizeOf(tree[child]) > 0.0)
                    {
                        children.push_back(child);
                    }
                }
                std::stable_sort(children.begin(), children.end(), [this](std::size_t a, std::size_t b) { return sizeOf(tree[a]) > sizeOf(tree[b]); });
                const double least = kSmallestMapBox * kSmallestMapBox * sizeOf(node) / (inside.width * inside.height);
                std::size_t shown = children.size();
                while (shown > 0 && sizeOf(tree[children[shown - 1]]) < least)
                {
                    --shown;
                }
                if (shown == 0)
                {
                    return;
                }
                if (shown + 1 == children.size())
                {
                    ++shown;   // one alone needs no box for the rest
                }
                std::vector<double> sizes;
                MapBox rest;
                double sizeOfRest = 0.0;
                for (std::size_t i = 0; i < children.size(); ++i)
                {
                    const MapNode& child = tree[children[i]];
                    if (i < shown)
                    {
                        sizes.push_back(sizeOf(child));
                        continue;
                    }
                    sizeOfRest += sizeOf(child);
                    rest.files += child.files;
                    rest.lines += child.lines;
                    rest.samples += child.samples;
                }
                if (shown != children.size())
                {
                    sizes.push_back(sizeOfRest);
                }
                boxes[box].kind = MapBox::Kind::Folder;
                const std::vector<Area> areas = squarified(sizes, inside);
                for (std::size_t i = 0; i < shown; ++i)
                {
                    place(children[i], areas[i], depth + 1);
                }
                if (shown != children.size())
                {
                    rest.kind = MapBox::Kind::Rest;
                    rest.node = index;
                    rest.depth = depth + 1;
                    std::tie(rest.left, rest.top, rest.width, rest.height) = std::tie(areas.back().left, areas.back().top, areas.back().width, areas.back().height);
                    boxes.push_back(rest);
                }
            }
        };
    }

    std::vector<MapNode> mapTree(const std::vector<MapFile>& files, const FileCosts& costs, bool hideSystem)
    {
        // Every folder on its own first; 0 is above the drives.
        std::vector<MapNode> all(1);
        std::map<std::pair<std::size_t, std::string>, std::size_t> folders;
        for (std::size_t i = 0; i < files.size(); ++i)
        {
            const std::size_t samples = files[i].file < costs.files.size() ? costs.files[files[i].file].own : 0;
            const std::vector<std::string> parts = partsOf(files[i].path);
            if (parts.empty() || (hideSystem && files[i].system && samples == 0))
            {
                continue;
            }
            std::size_t at = 0;
            for (std::size_t p = 0; p + 1 < parts.size(); ++p)
            {
                const auto [folder, added] = folders.try_emplace({ at, lowered(parts[p]) }, all.size());
                if (added)
                {
                    MapNode node;
                    node.name = parts[p];
                    node.path = at == 0 ? parts[p] : all[at].path + "/" + parts[p];
                    node.parent = at;
                    all[at].children.push_back(all.size());
                    all.push_back(std::move(node));
                }
                at = folder->second;
            }
            MapNode node;
            node.name = parts.back();
            node.path = files[i].path;
            node.parent = at;
            node.file = i;
            node.files = 1;
            node.lines = files[i].lines == 0 ? 1 : files[i].lines;   // so that it has a box
            node.samples = samples;
            for (std::size_t up = at;; up = all[up].parent)
            {
                all[up].files += 1;
                all[up].lines += node.lines;
                all[up].samples += node.samples;
                if (up == 0)
                {
                    break;
                }
            }
            all[at].children.push_back(all.size());
            all.push_back(std::move(node));
        }
        std::vector<MapNode> tree;
        if (all[0].files == 0)
        {
            return tree;
        }
        // Then again without the folders that hold only a folder. `parent`: in `tree`.
        struct Next
        {
            std::size_t from;
            std::size_t parent;
        };
        std::vector<Next> todo{ { 0, 0 } };
        for (std::size_t i = 0; i < todo.size(); ++i)
        {
            std::size_t from = todo[i].from;
            std::string name = all[from].name;
            while (all[from].children.size() == 1 && !all[all[from].children[0]].children.empty())
            {
                from = all[from].children[0];
                name += (name.empty() ? "" : "/") + all[from].name;
            }
            MapNode node = all[from];
            node.name = std::move(name);
            node.parent = todo[i].parent;
            node.children.clear();
            std::vector<std::pair<std::string, std::size_t>> children;
            for (const std::size_t child : all[from].children)
            {
                children.emplace_back(lowered(all[child].name), child);
            }
            std::sort(children.begin(), children.end());
            for (const auto& [ignored, child] : children)
            {
                node.children.push_back(todo.size());   // where it will be
                todo.push_back({ child, i });
            }
            tree.push_back(std::move(node));
        }
        return tree;
    }

    std::size_t folderAt(const std::vector<MapNode>& tree, const std::string& path)
    {
        const std::string wanted = lowered(path);
        for (std::size_t i = 0; i < tree.size(); ++i)
        {
            if (!tree[i].children.empty() && lowered(tree[i].path) == wanted)
            {
                return i;
            }
        }
        return 0;
    }

    std::vector<MapBox> mapBoxes(const std::vector<MapNode>& tree, std::size_t zoom, MapSize by, double width, double height, double title, double edge)
    {
        MapLayout layout{ tree, by, title, edge, {} };
        if (zoom < tree.size() && width > 0.0 && height > 0.0 && layout.sizeOf(tree[zoom]) > 0.0)
        {
            layout.place(zoom, { 0.0, 0.0, width, height }, 0);
        }
        return std::move(layout.boxes);
    }

    std::optional<std::size_t> boxBeside(const std::vector<MapBox>& boxes, std::size_t from, MapSide side)
    {
        constexpr double kSame = 0.01;   // pixels
        constexpr double kAside = 3.0;   // how much worse than away
        const MapBox& at = boxes[from];
        const bool level = side == MapSide::Left || side == MapSide::Right;
        std::optional<std::size_t> best;
        double least = 0.0;
        for (std::size_t i = 0; i < boxes.size(); ++i)
        {
            const MapBox& box = boxes[i];
            if (i == from || (box.kind != MapBox::Kind::File && box.kind != MapBox::Kind::Closed))
            {
                continue;
            }
            const double away = side == MapSide::Left ? at.left - box.left - box.width : side == MapSide::Right ? box.left - at.left - at.width
                              : side == MapSide::Above ? at.top - box.top - box.height : box.top - at.top - at.height;
            if (away < -kSame)
            {
                continue;
            }
            // From the middle of `from` to the nearest part of the box, across.
            const double middle = level ? at.top + at.height * 0.5 : at.left + at.width * 0.5;
            const double first = level ? box.top : box.left;
            const double last = first + (level ? box.height : box.width);
            const double aside = middle < first ? first - middle : middle > last ? middle - last : 0.0;
            const double distance = away + kAside * aside;
            if (!best || distance < least)
            {
                best = i;
                least = distance;
            }
        }
        return best;
    }
}
