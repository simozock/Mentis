#include "reordertarget.h"

#include "maplayout.h"
#include "mindmapmodel.h"

#include <algorithm>
#include <cmath>

// FEAT-043 (user's decision 2026-11-06): reordering on a timeline or a fishbone. A main topic takes its
// place along the axis by the pointer (the order also decides above or below); a subtopic goes to the
// main topic whose branch holds the pointer, or the nearest, in the place given by the pointer's height
// (subtopics run top to bottom in the model order on both sides of the axis).
ReorderTarget ReorderTarget::onAxis(const Scene &scene, const MindNode *dragged, const QPointF &point) {
    ReorderTarget result;
    const auto &boxOf = scene.box;
    const auto laidOut = [&](const MindNode *node) {
        return node != dragged && !node->floating && !node->summaryTopic && scene.shown(node);
    };
    const auto rowOf = [](const MindNode *node) {
        const auto &siblings = node->parent->children;
        return int(std::find_if(siblings.cbegin(), siblings.cend(), [node](const auto &child) { return child.get() == node; }) - siblings.cbegin());
    };
    const bool isMain = MapLayoutRules::setsTimeline(dragged->parent) || MapLayoutRules::setsFishbone(dragged->parent);
    const MindNode *head = isMain ? dragged->parent : dragged->parent->parent;
    const int s = MapStructure::directionOf(head) == MapStructure::Direction::Left ? -1 : 1;
    MindNode *parent = dragged->parent;
    if (!isMain) {
        qreal best = -1;
        for (const auto &child : head->children) {
            MindNode *main = child.get();
            if (main->floating || main->summaryTopic || !scene.shown(main) || (MapLayout::childrenHidden(main) && main != dragged->parent)) continue;
            QRectF branch = boxOf(main);
            for (const auto &subtopic : main->children) if (laidOut(subtopic.get())) branch = branch.united(boxOf(subtopic.get()));
            const qreal dx = std::max({branch.left() - point.x(), qreal(0), point.x() - branch.right()});
            const qreal dy = std::max({branch.top() - point.y(), qreal(0), point.y() - branch.bottom()});
            if (const qreal distance = std::hypot(dx, dy); best < 0 || distance < best) { best = distance; parent = main; }
        }
    }
    QList<MindNode *> siblings;
    for (const auto &child : parent->children) if (laidOut(child.get())) siblings.append(child.get());
    const auto along = [&](const QPointF &at) { return isMain ? s * at.x() : at.y(); };
    int index = 0;
    while (index < siblings.size() && along(boxOf(siblings[index]).center()) < along(point)) ++index;
    if (siblings.isEmpty()) result.row = parent == scene.model->root() ? scene.model->firstFloatingRow() : int(parent->children.size());
    else result.row = index < siblings.size() ? rowOf(siblings[index]) : rowOf(siblings.back()) + 1;
    if (parent == dragged->parent) {
        const int from = rowOf(dragged);
        if ((from < result.row ? result.row - 1 : result.row) == from) return {};
    }
    // The slot: between the neighbours along the axis (on the side the new order gives), or along the bone.
    const QRectF headBox = boxOf(head);
    QPointF centre;
    if (isMain) {
        const qreal previous = index > 0 ? boxOf(siblings[index - 1]).center().x() : (s > 0 ? headBox.right() : headBox.left());
        const qreal next = index < siblings.size() ? boxOf(siblings[index]).center().x() : previous + s * 2 * kSlotPx.width();
        const int v = index % 2 == 0 ? -1 : 1;  // the layout puts even places above the axis
        centre = QPointF((previous + next) / 2, headBox.center().y() + v * (headBox.height() / 2 + kSlotPx.height()));
        result.from = QPointF(centre.x(), headBox.center().y());
    } else {
        const QRectF parentBox = boxOf(parent);
        const bool above = parentBox.center().y() < headBox.center().y();
        qreal y = parentBox.center().y() + (above ? 1 : -1) * (parentBox.height() / 2 + kSlotPx.height());
        if (!siblings.isEmpty()) {
            const qreal gap = scene.layout->spacing().sibling;
            if (index == 0) y = boxOf(siblings.front()).top() - gap / 2 - kSlotPx.height() / 2;
            else if (index == siblings.size()) y = boxOf(siblings.back()).bottom() + gap / 2 + kSlotPx.height() / 2;
            else y = (boxOf(siblings[index - 1]).bottom() + boxOf(siblings[index]).top()) / 2;
        }
        const qreal x = siblings.isEmpty() ? parentBox.center().x() + s * kSlotPx.width()
                                           : boxOf(siblings[std::min<qsizetype>(index, siblings.size() - 1)]).center().x();
        centre = QPointF(x, y);
        result.from = parentBox.center();
    }
    result.slot = QRectF(centre - QPointF(kSlotPx.width() / 2, kSlotPx.height() / 2), kSlotPx);
    result.parent = parent;
    result.kind = Kind::Insert;
    return result;
}

ReorderTarget ReorderTarget::at(const Scene &scene, const MindNode *dragged, const QPointF &point) {
    ReorderTarget result;
    if (!dragged || !dragged->parent || !scene.model || !scene.layout) return result;  // the central topic does not move
    if (MapLayout::laidOnAxis(dragged)) return onAxis(scene, dragged, point);
    MindNode *root = scene.model->root();
    const MapLayout &layout = *scene.layout;
    const auto &boxOf = scene.box;
    // Candidates: laid-out topics shown, outside the dragged branch (free topics and their branches not).
    const auto candidate = [&](const MindNode *node) {
        if (!scene.shown(node) || !layout.autoPositions().contains(const_cast<MindNode *>(node))) return false;
        for (const MindNode *up = node; up; up = up->parent) if (up == dragged) return false;
        return true;
    };
    // The side a topic's children grow towards; for the central topic the pointer's.
    const auto outward = [&](const MindNode *node) {
        if (node == root) return point.x() < boxOf(root).center().x() ? -1 : 1;
        return layout.sideOf(node) < 0 ? -1 : 1;
    };
    // The parent's laid-out children on side s, top to bottom, without the dragged one (floating
    // topics are not branches of the central topic).
    const auto visualChildren = [&](const MindNode *parent, int s) {
        QList<MindNode *> list;
        for (const auto &child : parent->children)
            if (child.get() != dragged && !child->floating && candidate(child.get()) && (parent != root || outward(child.get()) == s)) list.append(child.get());
        std::sort(list.begin(), list.end(), [&](const MindNode *x, const MindNode *y) { return boxOf(x).center().y() < boxOf(y).center().y(); });
        return list;
    };
    // 1. On a topic: its child, at the end. 2. Beyond its outer side: the nearest.
    MindNode *parent = nullptr;
    bool onBody = false;
    qreal bestDistance = 0;
    for (MindNode *node : scene.nodes) {
        if (!candidate(node)) continue;
        const QRectF box = boxOf(node);
        if (box.adjusted(-kBodyMarginPx, -kBodyMarginPx, kBodyMarginPx, kBodyMarginPx).contains(point)) {
            parent = node;
            onBody = true;
            break;
        }
        const int s = outward(node);
        const qreal distance = (point.x() - (s > 0 ? box.right() : box.left())) * s;
        if (distance < 0) continue;
        const QList<MindNode *> children = visualChildren(node, s);
        QRectF span = box;
        qreal reach = kLeafReachPx;
        if (!children.isEmpty()) {
            reach = 0;
            for (const MindNode *child : children) {
                const QRectF childBox = boxOf(child);
                span = span.united(childBox);
                reach = std::max(reach, (s > 0 ? childBox.right() - box.right() : box.left() - childBox.left()));
            }
        }
        if (distance > reach || point.y() < span.top() - kVerticalReachPx || point.y() > span.bottom() + kVerticalReachPx) continue;
        if (!parent || distance < bestDistance) { parent = node; bestDistance = distance; }
    }
    if (!parent) {
        // On the background: a floating topic, but not over the topic itself.
        const QRectF own = boxOf(dragged);
        if (!own.adjusted(-kBodyMarginPx, -kBodyMarginPx, kBodyMarginPx, kBodyMarginPx).contains(point)) result.kind = Kind::Float;
        return result;
    }
    const int s = outward(parent);
    const QList<MindNode *> children = visualChildren(parent, s);
    const auto rowOf = [](const MindNode *node) {
        const auto &siblings = node->parent->children;
        return int(std::find_if(siblings.cbegin(), siblings.cend(), [node](const auto &child) { return child.get() == node; }) - siblings.cbegin());
    };
    // The place among the visible children (from the top): on the topic = last in the order.
    const bool mirrored = parent == root && s < 0;  // on the left the main branches go bottom to top
    int index = int(children.size());
    if (!onBody) {
        index = 0;
        while (index < children.size() && boxOf(children[index]).center().y() < point.y()) ++index;
    } else if (mirrored) {
        index = 0;  // last in the order = top left
    }
    if (children.isEmpty()) result.row = int(parent->children.size());
    else if (index < children.size()) result.row = rowOf(children[index]) + (mirrored ? 1 : 0);
    else result.row = rowOf(children.back()) + (mirrored ? 0 : 1);
    if (onBody && !mirrored) result.row = int(parent->children.size());
    if (parent == root) result.row = std::min(result.row, scene.model->firstFloatingRow());  // before the floating topics
    result.parent = parent;
    // FEAT-058: a floating topic dropped on the central topic always gets a side: it joins the map.
    if (parent == root && (dragged->floating || s != layout.sideOf(dragged))) result.side = s;
    // Same parent and same place (as MindMapModel::moveNode): no effect.
    if (parent == dragged->parent && result.side == 0) {
        const int from = rowOf(dragged);
        const int destination = from < result.row ? result.row - 1 : result.row;
        if (destination == from) return {};
    }
    // The slot: at the children's distance from the parent, between the near siblings (or at the
    // parent's middle when it has no children on that side).
    const QRectF box = boxOf(parent);
    const qreal gap = parent == root ? layout.spacing().rootLevel : layout.spacing().level;
    qreal y = box.center().y();
    if (!children.isEmpty()) {
        if (index == 0) y = boxOf(children.front()).top() - layout.spacing().sibling / 2 - kSlotPx.height() / 2;
        else if (index == children.size()) y = boxOf(children.back()).bottom() + layout.spacing().sibling / 2 + kSlotPx.height() / 2;
        else y = (boxOf(children[index - 1]).bottom() + boxOf(children[index]).top()) / 2;
    }
    const qreal x = s > 0 ? box.right() + gap : box.left() - gap - kSlotPx.width();
    result.slot = QRectF(QPointF(x, y - kSlotPx.height() / 2), kSlotPx);
    result.from = scene.branchStart(parent, s > 0);
    result.kind = onBody ? Kind::Child : Kind::Insert;
    return result;
}
