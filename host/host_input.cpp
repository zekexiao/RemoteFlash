// Ordered input execution on the host: authorization gating, the exact point
// where pointer moves are released behind a pending button op, and the
// versioned-paste handoff to the clipboard module.

#include <algorithm>

#include "clipboard_sync.h"
#include "host_network_impl.h"
#include "input_inject.h"
#include "remoteflash/clock.h"

void HostNetwork::clearPendingInput() {
    inputPipe.clearPending();
    pendingMove.reset();
    lastPointerSeq = 0;
    lastConsumedSeq = 0;
    injectReleaseAllHeld();
}

void HostNetwork::applyPendingMove() {
    if (!pendingMove || !activePath)
        return;
    if (pendingMove->afterOp == 0 || pendingMove->afterOp <= lastConsumedSeq) {
        injectPointerMove(pendingMove->x, pendingMove->y, monRect);
        pendingMove.reset();
    }
}

void HostNetwork::executeOp(const std::vector<uint8_t>& msg) {
    InputOpMsg op;
    if (!parseInputOp(msg, op))
        return;
    if (op.kind == InputOpKind::Paste) {
        queuePasteResult(op.seq, doPaste(op.clock));
        return;
    }
    injectInputOp(op, monRect);
    if (op.kind == InputOpKind::Button || op.kind == InputOpKind::Wheel) {
        lastPointerSeq = std::max(lastPointerSeq, op.pointerSeq);
        if (pendingMove && pendingMove->pointerSeq <= op.pointerSeq)
            pendingMove.reset();
        applyPendingMove();
    }
}

InputPipeline::Verdict HostNetwork::gate(uint64_t seq, const std::vector<uint8_t>& msg) {
    (void)seq;
    InputOpMsg op;
    if (!parseInputOp(msg, op))
        return InputPipeline::Verdict::ConsumeStale;
    if (op.kind == InputOpKind::ReleaseAll)
        return InputPipeline::Verdict::Execute;  // cleanup is always allowed
    if (op.auth.senderAllowRev > clientAuthz.revision())
        return InputPipeline::Verdict::Wait;  // AllowUpdate not here yet
    if (op.auth.receiverAllowRev > hostAllowRev)
        return InputPipeline::Verdict::Wait;
    if (op.auth.senderAllowRev < clientAuthz.revision() || op.auth.receiverAllowRev < hostAllowRev)
        return InputPipeline::Verdict::ConsumeStale;  // consume in order, never execute
    uint32_t required = 0;
    switch (op.kind) {
    case InputOpKind::Key: required = kCapKeyPhysical; break;
    case InputOpKind::CommitText:
    case InputOpKind::Edit: required = kCapTextEdit; break;
    case InputOpKind::Button:
    case InputOpKind::Wheel: required = kCapPointer; break;
    case InputOpKind::Paste: required = kCapPasteVersioned; break;
    default: break;
    }
    return (effective() & required) ? InputPipeline::Verdict::Execute : InputPipeline::Verdict::ConsumeStale;
}

void HostNetwork::runInputPipeline(uint64_t now) {
    std::vector<std::vector<uint8_t>> executed;
    bool fatal = false;
    inputPipe.tick(now, [this](uint64_t s, const std::vector<uint8_t>& m) { return gate(s, m); }, executed, fatal);
    if (fatal) {
        if (activePath)
            terminatePath(*activePath, "input sequence gap");
        return;
    }
    for (const auto& msg : executed)
        executeOp(msg);
    lastConsumedSeq = std::max(lastConsumedSeq, inputPipe.nextSeq() - 1);
    applyPendingMove();
}

void HostNetwork::handlePointerMove(HostPath& p, const PointerMoveMsg& move) {
    if (&p != activePath)
        return;
    if (move.auth.senderAllowRev != clientAuthz.revision() || move.auth.receiverAllowRev != hostAllowRev)
        return;
    if (!(effective() & kCapPointer))
        return;
    if (move.pointerSeq <= lastPointerSeq)
        return;
    lastPointerSeq = move.pointerSeq;
    if (move.afterOp == 0 || move.afterOp <= lastConsumedSeq) {
        injectPointerMove(move.x, move.y, monRect);
        if (pendingMove && pendingMove->pointerSeq <= move.pointerSeq)
            pendingMove.reset();
    } else if (!pendingMove || move.pointerSeq >= pendingMove->pointerSeq) {
        pendingMove = move;
    }
}

void HostNetwork::queuePasteResult(uint64_t seq, PasteStatus status) {
    if (!activePath)
        return;
    uint8_t m[32];
    const size_t n = buildPasteResult(m, seq, status);
    if (n)
        activePath->ch.rtx.queue({m, n});
}

PasteStatus HostNetwork::doPaste(uint64_t clock) {
    if (!(effective() & kCapPasteVersioned))
        return PasteStatus::Denied;
    std::lock_guard lk(clip.m);
    if (clip.appliedClock != clock || clip.appliedLocalGen != clip.localGen)
        return PasteStatus::Stale;
    injectPasteShortcut();
    return PasteStatus::Committed;
}
