#include "bess_core/scene/layout_ops.h"
#include "bess_core/scene/entt_components.h"
#include "simulation_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Bess::Core::Canvas::Layout {
    namespace {
        template <typename T> struct PairHash {
            size_t operator()(const std::pair<T, T> &value) const noexcept {
                const auto lhs = std::hash<T>{}(value.first);
                const auto rhs = std::hash<T>{}(value.second);
                return lhs ^ (rhs << 1);
            }
        };

        struct LayoutNode {
            entt::entity entity = entt::null;
            UUID entityId = UUID::null;
            UUID simId = UUID::null;
            std::string name;
            float width = 120.f;
            float height = 96.f;
            float currentY = 0.f;
            float provisionalY = 0.f;
            int rank = 0;
            bool boundaryInput = false;
            bool boundaryOutput = false;
            std::unordered_map<size_t, int> incoming;
            std::unordered_map<size_t, int> outgoing;
        };

        struct MetaNode {
            std::vector<size_t> members;
            std::unordered_map<int, int> incoming;
            std::unordered_map<int, int> outgoing;
            std::string stableName;
            uint64_t stableId = 0;
            int rank = 0;
            bool hasBoundaryInput = false;
            bool hasBoundaryOutput = false;
        };

        uint64_t uuidKey(const UUID &uuid) {
            return static_cast<uint64_t>(uuid);
        }

        float normalizeExtent(float value, float fallback) {
            return value > 0.f ? value : fallback;
        }

        glm::vec2 estimateNodeSize(const ISceneState &sceneState,
                                   const entt::registry &reg,
                                   entt::entity entity,
                                   const ECS::Comps::Transform &tf,
                                   const std::string &name) {
            if (tf.scale.x > 0.f && tf.scale.y > 0.f) {
                return tf.scale;
            }

            size_t inputCount = 0;
            size_t outputCount = 0;
            if (const auto *children =
                    reg.try_get<ECS::Comps::Children>(entity)) {
                for (const UUID &childId : children->children) {
                    const entt::entity childEnt =
                        sceneState.findEntity(childId);
                    if (childEnt == entt::null || !reg.valid(childEnt)) {
                        continue;
                    }
                    const auto *port = reg.try_get<ECS::Comps::Port>(childEnt);
                    if (!port || port->isResizeTrigger) {
                        continue;
                    }
                    if (port->dir == ::Bess::SimEngine::PortDirection::input) {
                        ++inputCount;
                    } else if (port->dir ==
                               ::Bess::SimEngine::PortDirection::output) {
                        ++outputCount;
                    }
                }
            }

            const size_t longestSide = std::max(inputCount, outputCount);
            const float estimatedWidth =
                std::max(120.f, 28.f + (static_cast<float>(name.size()) * 9.f));
            const float estimatedHeight =
                52.f +
                (static_cast<float>(std::max<size_t>(1, longestSide)) * 32.f);
            return {estimatedWidth, estimatedHeight};
        }

        int nodePriority(const LayoutNode &node) {
            if (node.boundaryInput) {
                return 0;
            }
            if (node.boundaryOutput) {
                return 2;
            }
            return 1;
        }

        std::vector<LayoutNode> collectLayoutNodes(ISceneState &sceneState) {
            auto &reg = sceneState.getRegistry();
            auto view =
                reg.view<ECS::Comps::SimEngineHandle,
                         ECS::Comps::Transform,
                         ECS::Comps::Id>(entt::exclude<ECS::Comps::Parent>);

            std::vector<LayoutNode> nodes;
            for (const entt::entity entity : view) {
                const auto &handle =
                    view.get<ECS::Comps::SimEngineHandle>(entity);
                if (handle.simId == UUID::null) {
                    continue;
                }
                const auto &tf = view.get<ECS::Comps::Transform>(entity);
                const auto &idComp = view.get<ECS::Comps::Id>(entity);

                std::string name;
                if (const auto *label = reg.try_get<ECS::Comps::Label>(entity);
                    label && !label->text.empty()) {
                    name = label->text;
                } else if (handle.def) {
                    name = handle.def->getName();
                }

                LayoutNode node;
                node.entity = entity;
                node.entityId = idComp.id;
                node.simId = handle.simId;
                node.name = std::move(name);
                node.currentY = tf.position.y;
                const glm::vec2 size =
                    estimateNodeSize(sceneState, reg, entity, tf, node.name);
                node.width = normalizeExtent(size.x, 120.f);
                node.height = normalizeExtent(size.y, 96.f);

                if (const auto *boundary =
                        reg.try_get<ECS::Comps::ModuleBoundary>(entity)) {
                    node.boundaryInput =
                        boundary->role == ECS::Comps::ModuleBoundaryRole::input;
                    node.boundaryOutput = !node.boundaryInput;
                } else if (handle.def) {
                    const auto behavior = handle.def->getBehaviorType();
                    node.boundaryInput =
                        behavior ==
                        ::Bess::SimEngine::ComponentBehaviorType::input;
                    node.boundaryOutput =
                        behavior ==
                        ::Bess::SimEngine::ComponentBehaviorType::output;
                }

                nodes.push_back(std::move(node));
            }

            std::ranges::sort(
                nodes, [](const LayoutNode &lhs, const LayoutNode &rhs) {
                    if (lhs.currentY != rhs.currentY) {
                        return lhs.currentY < rhs.currentY;
                    }
                    const int lhsPriority = nodePriority(lhs);
                    const int rhsPriority = nodePriority(rhs);
                    if (lhsPriority != rhsPriority) {
                        return lhsPriority < rhsPriority;
                    }
                    if (lhs.name != rhs.name) {
                        return lhs.name < rhs.name;
                    }
                    return uuidKey(lhs.simId) < uuidKey(rhs.simId);
                });

            return nodes;
        }

        size_t buildEdges(std::vector<LayoutNode> &nodes,
                          ::Bess::SimEngine::SimulationEngine &simEngine) {
            std::unordered_map<UUID, size_t> indexBySimId;
            indexBySimId.reserve(nodes.size());
            for (size_t i = 0; i < nodes.size(); ++i) {
                indexBySimId[nodes[i].simId] = i;
            }

            std::unordered_map<std::pair<size_t, size_t>, int, PairHash<size_t>>
                edgeWeights;
            for (size_t i = 0; i < nodes.size(); ++i) {
                const auto connections =
                    simEngine.getConnections(nodes[i].simId);
                for (const auto &slotConnections : connections.outputs) {
                    for (const auto &[dstId, dstSlot] : slotConnections) {
                        (void)dstSlot;
                        const auto dstIt = indexBySimId.find(dstId);
                        if (dstIt == indexBySimId.end() || dstIt->second == i) {
                            continue;
                        }
                        edgeWeights[{i, dstIt->second}] += 1;
                    }
                }
            }

            for (const auto &[edge, weight] : edgeWeights) {
                nodes[edge.first].outgoing[edge.second] += weight;
                nodes[edge.second].incoming[edge.first] += weight;
            }

            return edgeWeights.size();
        }

        std::vector<int>
        computeSccIndices(const std::vector<LayoutNode> &nodes,
                          std::vector<std::vector<size_t>> &sccs) {
            std::vector<int> discovery(nodes.size(), -1);
            std::vector<int> lowLink(nodes.size(), -1);
            std::vector<bool> onStack(nodes.size(), false);
            std::vector<size_t> stack;
            std::vector<int> sccIndex(nodes.size(), -1);
            int nextDiscovery = 0;

            std::function<void(size_t)> strongConnect = [&](size_t nodeIndex) {
                discovery[nodeIndex] = nextDiscovery;
                lowLink[nodeIndex] = nextDiscovery;
                ++nextDiscovery;

                stack.push_back(nodeIndex);
                onStack[nodeIndex] = true;

                for (const auto &[neighborIndex, weight] :
                     nodes[nodeIndex].outgoing) {
                    (void)weight;
                    if (discovery[neighborIndex] == -1) {
                        strongConnect(neighborIndex);
                        lowLink[nodeIndex] = std::min(lowLink[nodeIndex],
                                                      lowLink[neighborIndex]);
                    } else if (onStack[neighborIndex]) {
                        lowLink[nodeIndex] = std::min(lowLink[nodeIndex],
                                                      discovery[neighborIndex]);
                    }
                }

                if (lowLink[nodeIndex] != discovery[nodeIndex]) {
                    return;
                }

                sccs.emplace_back();
                const int currentScc = static_cast<int>(sccs.size() - 1);
                while (!stack.empty()) {
                    const size_t member = stack.back();
                    stack.pop_back();
                    onStack[member] = false;
                    sccIndex[member] = currentScc;
                    sccs.back().push_back(member);
                    if (member == nodeIndex) {
                        break;
                    }
                }
            };

            for (size_t i = 0; i < nodes.size(); ++i) {
                if (discovery[i] == -1) {
                    strongConnect(i);
                }
            }

            return sccIndex;
        }

        std::vector<MetaNode>
        buildMetaGraph(const std::vector<LayoutNode> &nodes,
                       const std::vector<int> &sccIndex,
                       const std::vector<std::vector<size_t>> &sccs) {
            std::vector<MetaNode> metaNodes(sccs.size());

            for (size_t i = 0; i < sccs.size(); ++i) {
                auto &metaNode = metaNodes[i];
                metaNode.members = sccs[i];

                uint64_t stableId = 0;
                bool hasStableId = false;
                for (const size_t memberIndex : sccs[i]) {
                    const auto &node = nodes[memberIndex];
                    metaNode.hasBoundaryInput =
                        metaNode.hasBoundaryInput || node.boundaryInput;
                    metaNode.hasBoundaryOutput =
                        metaNode.hasBoundaryOutput || node.boundaryOutput;

                    if (metaNode.stableName.empty() ||
                        node.name < metaNode.stableName) {
                        metaNode.stableName = node.name;
                    }

                    const uint64_t currentId = uuidKey(node.simId);
                    if (!hasStableId || currentId < stableId) {
                        stableId = currentId;
                        hasStableId = true;
                    }
                }

                metaNode.stableId = stableId;
            }

            for (size_t nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex) {
                const int srcMeta = sccIndex[nodeIndex];
                for (const auto &[neighborIndex, weight] :
                     nodes[nodeIndex].outgoing) {
                    const int dstMeta = sccIndex[neighborIndex];
                    if (srcMeta == dstMeta) {
                        continue;
                    }
                    metaNodes[srcMeta].outgoing[dstMeta] += weight;
                    metaNodes[dstMeta].incoming[srcMeta] += weight;
                }
            }

            return metaNodes;
        }

        std::vector<int>
        buildTopologicalOrder(const std::vector<MetaNode> &metaNodes) {
            std::vector<int> indegree(metaNodes.size(), 0);
            for (size_t i = 0; i < metaNodes.size(); ++i) {
                indegree[i] = static_cast<int>(metaNodes[i].incoming.size());
            }

            const auto sortMeta = [&](std::vector<int> &metaIds) {
                std::ranges::sort(metaIds, [&](int lhs, int rhs) {
                    if (metaNodes[lhs].stableName !=
                        metaNodes[rhs].stableName) {
                        return metaNodes[lhs].stableName <
                               metaNodes[rhs].stableName;
                    }
                    return metaNodes[lhs].stableId < metaNodes[rhs].stableId;
                });
            };

            std::vector<int> ready;
            ready.reserve(metaNodes.size());
            for (size_t i = 0; i < metaNodes.size(); ++i) {
                if (indegree[i] == 0) {
                    ready.push_back(static_cast<int>(i));
                }
            }
            sortMeta(ready);

            std::vector<int> order;
            order.reserve(metaNodes.size());
            while (!ready.empty()) {
                const int current = ready.front();
                ready.erase(ready.begin());
                order.push_back(current);

                for (const auto &[next, weight] : metaNodes[current].outgoing) {
                    (void)weight;
                    indegree[next] -= 1;
                    if (indegree[next] == 0) {
                        ready.push_back(next);
                    }
                }
                sortMeta(ready);
            }

            if (order.size() == metaNodes.size()) {
                return order;
            }

            for (size_t i = 0; i < metaNodes.size(); ++i) {
                if (std::ranges::find(order, static_cast<int>(i)) ==
                    order.end()) {
                    order.push_back(static_cast<int>(i));
                }
            }
            return order;
        }

        void assignRanks(std::vector<LayoutNode> &nodes,
                         std::vector<MetaNode> &metaNodes) {
            if (nodes.empty()) {
                return;
            }

            const auto topologicalOrder = buildTopologicalOrder(metaNodes);
            std::vector<int> longestPath(metaNodes.size(), 0);

            for (const int metaIndex : topologicalOrder) {
                for (const auto &[nextMeta, weight] :
                     metaNodes[metaIndex].outgoing) {
                    (void)weight;
                    longestPath[nextMeta] = std::max(
                        longestPath[nextMeta], longestPath[metaIndex] + 1);
                }
            }

            int maxRank = 0;
            for (const int rank : longestPath) {
                maxRank = std::max(maxRank, rank);
            }

            for (size_t i = 0; i < metaNodes.size(); ++i) {
                auto &metaNode = metaNodes[i];
                const bool isIsolated =
                    metaNode.incoming.empty() && metaNode.outgoing.empty();

                int rank = longestPath[i];
                if (metaNode.hasBoundaryInput || metaNode.incoming.empty()) {
                    rank = 0;
                }
                if (metaNode.hasBoundaryOutput ||
                    (metaNode.outgoing.empty() && !isIsolated)) {
                    rank = std::max(rank, maxRank);
                }
                metaNode.rank = rank;
            }

            std::vector<int> uniqueRanks;
            uniqueRanks.reserve(metaNodes.size());
            for (const auto &metaNode : metaNodes) {
                uniqueRanks.push_back(metaNode.rank);
            }
            std::ranges::sort(uniqueRanks);
            uniqueRanks.erase(std::ranges::unique(uniqueRanks).begin(),
                              uniqueRanks.end());

            for (auto &metaNode : metaNodes) {
                metaNode.rank = static_cast<int>(
                    std::ranges::find(uniqueRanks, metaNode.rank) -
                    uniqueRanks.begin());
                for (const size_t member : metaNode.members) {
                    nodes[member].rank = metaNode.rank;
                }
            }
        }

        std::vector<std::vector<size_t>>
        buildLayers(const std::vector<LayoutNode> &nodes) {
            int maxRank = 0;
            for (const auto &node : nodes) {
                maxRank = std::max(maxRank, node.rank);
            }

            std::vector<std::vector<size_t>> layers(
                static_cast<size_t>(maxRank + 1));
            for (size_t i = 0; i < nodes.size(); ++i) {
                layers[nodes[i].rank].push_back(i);
            }

            for (auto &layer : layers) {
                std::ranges::sort(layer, [&](size_t lhs, size_t rhs) {
                    const auto &lhsNode = nodes[lhs];
                    const auto &rhsNode = nodes[rhs];
                    if (lhsNode.currentY != rhsNode.currentY) {
                        return lhsNode.currentY < rhsNode.currentY;
                    }
                    const int lhsPriority = nodePriority(lhsNode);
                    const int rhsPriority = nodePriority(rhsNode);
                    if (lhsPriority != rhsPriority) {
                        return lhsPriority < rhsPriority;
                    }
                    if (lhsNode.name != rhsNode.name) {
                        return lhsNode.name < rhsNode.name;
                    }
                    return uuidKey(lhsNode.simId) < uuidKey(rhsNode.simId);
                });
            }
            return layers;
        }

        void assignLayerYPositions(const std::vector<size_t> &layer,
                                   std::vector<LayoutNode> &nodes,
                                   float rowSpacing) {
            if (layer.empty()) {
                return;
            }

            float totalHeight = 0.f;
            for (const size_t nodeIndex : layer) {
                totalHeight += nodes[nodeIndex].height;
            }
            totalHeight += rowSpacing * static_cast<float>(layer.size() - 1);

            float cursorY = -totalHeight * 0.5f;
            for (const size_t nodeIndex : layer) {
                cursorY += nodes[nodeIndex].height * 0.5f;
                nodes[nodeIndex].provisionalY = cursorY;
                cursorY += (nodes[nodeIndex].height * 0.5f) + rowSpacing;
            }
        }

        std::optional<float> computeIdealY(const LayoutNode &node,
                                           const std::vector<LayoutNode> &nodes,
                                           bool useIncoming) {
            const auto &edges = useIncoming ? node.incoming : node.outgoing;
            float weightedSum = 0.f;
            float totalWeight = 0.f;

            for (const auto &[neighborIndex, edgeWeight] : edges) {
                const auto &neighbor = nodes[neighborIndex];
                if (neighbor.rank == node.rank) {
                    continue;
                }
                const int rankDistance =
                    std::max(1, std::abs(neighbor.rank - node.rank));
                const float weight = static_cast<float>(edgeWeight) /
                                     static_cast<float>(rankDistance);
                weightedSum += neighbor.provisionalY * weight;
                totalWeight += weight;
            }

            if (totalWeight <= 0.f) {
                return std::nullopt;
            }
            return weightedSum / totalWeight;
        }

        void reorderLayer(std::vector<size_t> &layer,
                          std::vector<LayoutNode> &nodes,
                          const HierarchicalLayoutOptions &options,
                          bool useIncoming) {
            if (layer.size() < 2) {
                assignLayerYPositions(layer, nodes, options.rowSpacing);
                return;
            }

            std::unordered_map<size_t, size_t> previousOrder;
            previousOrder.reserve(layer.size());
            std::unordered_map<size_t, std::optional<float>> idealYByNode;
            idealYByNode.reserve(layer.size());

            for (size_t i = 0; i < layer.size(); ++i) {
                previousOrder[layer[i]] = i;
                idealYByNode[layer[i]] =
                    computeIdealY(nodes[layer[i]], nodes, useIncoming);
            }

            std::ranges::stable_sort(layer, [&](size_t lhs, size_t rhs) {
                const auto &lhsIdeal = idealYByNode.at(lhs);
                const auto &rhsIdeal = idealYByNode.at(rhs);

                if (lhsIdeal.has_value() && rhsIdeal.has_value()) {
                    if (std::abs(*lhsIdeal - *rhsIdeal) > 0.5f) {
                        return *lhsIdeal < *rhsIdeal;
                    }
                } else if (lhsIdeal.has_value() != rhsIdeal.has_value()) {
                    return lhsIdeal.has_value();
                }

                if (previousOrder.at(lhs) != previousOrder.at(rhs)) {
                    return previousOrder.at(lhs) < previousOrder.at(rhs);
                }
                const int lhsPriority = nodePriority(nodes[lhs]);
                const int rhsPriority = nodePriority(nodes[rhs]);
                if (lhsPriority != rhsPriority) {
                    return lhsPriority < rhsPriority;
                }
                if (nodes[lhs].name != nodes[rhs].name) {
                    return nodes[lhs].name < nodes[rhs].name;
                }
                return uuidKey(nodes[lhs].simId) < uuidKey(nodes[rhs].simId);
            });

            assignLayerYPositions(layer, nodes, options.rowSpacing);
        }

        std::vector<float>
        computeLayerCenters(const std::vector<std::vector<size_t>> &layers,
                            const std::vector<LayoutNode> &nodes,
                            float layerSpacing) {
            std::vector<float> layerWidths(layers.size(), 120.f);
            for (size_t i = 0; i < layers.size(); ++i) {
                float width = 120.f;
                for (const size_t nodeIndex : layers[i]) {
                    width = std::max(width, nodes[nodeIndex].width);
                }
                layerWidths[i] = width;
            }

            std::vector<float> centers(layers.size(), 0.f);
            if (layers.empty()) {
                return centers;
            }

            centers[0] = layerWidths[0] * 0.5f;
            for (size_t i = 1; i < layers.size(); ++i) {
                centers[i] = centers[i - 1] + (layerWidths[i - 1] * 0.5f) +
                             layerSpacing + (layerWidths[i] * 0.5f);
            }

            const float minX = centers.front() - (layerWidths.front() * 0.5f);
            const float maxX = centers.back() + (layerWidths.back() * 0.5f);
            const float offset = (minX + maxX) * 0.5f;

            for (float &center : centers) {
                center -= offset;
            }
            return centers;
        }
    } // namespace

    HierarchicalLayoutResult
    applyHierarchicalLayout(ISceneState &sceneState,
                            ::Bess::SimEngine::SimulationEngine &simEngine,
                            TxnContext *txnCtx,
                            const HierarchicalLayoutOptions &options) {
        HierarchicalLayoutResult result;

        auto nodes = collectLayoutNodes(sceneState);
        result.laidOutNodes = nodes.size();
        if (nodes.size() < 2) {
            result.applied = !nodes.empty();
            return result;
        }

        result.uniqueEdges = buildEdges(nodes, simEngine);
        if (result.uniqueEdges == 0) {
            result.applied = false;
            return result;
        }

        std::vector<std::vector<size_t>> sccs;
        const auto sccIndex = computeSccIndices(nodes, sccs);
        auto metaNodes = buildMetaGraph(nodes, sccIndex, sccs);
        assignRanks(nodes, metaNodes);

        auto layers = buildLayers(nodes);
        for (auto &layer : layers) {
            assignLayerYPositions(layer, nodes, options.rowSpacing);
        }

        const int sweepCount = std::max(1, options.crossingReductionPasses);
        for (int pass = 0; pass < sweepCount; ++pass) {
            for (size_t rank = 1; rank < layers.size(); ++rank) {
                reorderLayer(layers[rank], nodes, options, true);
            }
            for (size_t rank = layers.size(); rank-- > 0;) {
                if (rank + 1 >= layers.size()) {
                    continue;
                }
                reorderLayer(layers[rank], nodes, options, false);
            }
        }

        const auto layerCenters =
            computeLayerCenters(layers, nodes, options.layerSpacing);
        auto &reg = sceneState.getRegistry();
        const bool recordTxn = txnCtx != nullptr && txnCtx->started;
        bool movedAny = false;

        for (const auto &layer : layers) {
            for (const size_t nodeIndex : layer) {
                const auto &node = nodes[nodeIndex];
                if (!reg.valid(node.entity) ||
                    !reg.all_of<ECS::Comps::Transform>(node.entity)) {
                    continue;
                }
                auto &tf = reg.get<ECS::Comps::Transform>(node.entity);
                const float newX = layerCenters[node.rank];
                const float newY = node.provisionalY;
                if (std::abs(tf.position.x - newX) <= 1e-4f &&
                    std::abs(tf.position.y - newY) <= 1e-4f) {
                    continue;
                }

                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::Transform>(
                        node.entityId, ChangeType::update);
                }
                tf.position.x = newX;
                tf.position.y = newY;
                if (recordTxn) {
                    change.valPtr = &tf;
                    txnCtx->submitChange(change);
                }
                movedAny = true;
            }
        }

        // Clear cached routes and stale manual wire bends when nodes move so
        // wires re-route cleanly around the newly ranked layout.
        if (movedAny) {
            auto connView = reg.view<ECS::Comps::Id, ECS::Comps::Connection>();
            for (const entt::entity connEnt : connView) {
                reg.remove<ECS::Comps::ConnectionRouteCache>(connEnt);

                auto &conn = connView.get<ECS::Comps::Connection>(connEnt);
                if (!conn.hasCustomSegments && conn.segments.empty()) {
                    continue;
                }
                const UUID connId = connView.get<ECS::Comps::Id>(connEnt).id;
                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::Connection>(
                        connId, ChangeType::update);
                }
                conn.hasCustomSegments = false;
                conn.segments.clear();
                if (recordTxn) {
                    change.valPtr = &conn;
                    txnCtx->submitChange(change);
                }
            }
        }

        result.applied = true;
        return result;
    }
} // namespace Bess::Core::Canvas::Layout
