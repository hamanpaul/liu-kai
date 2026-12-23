package com.hamanpaul.liukai.doctor;

import kotlin.Unit;
import kotlin.jvm.functions.Function0;
import kotlin.jvm.functions.Function1;

/** A typed Java consumer of the same callback API used by Kotlin callers. */
public final class DoctorRingJavaCaller {
    private DoctorRingJavaCaller() {}

    public static boolean tryWrite(
            DoctorSpscRing ring, Function1<? super DoctorQueueSlot, Unit> write) {
        return ring.tryWrite(write);
    }

    public static boolean poll(
            DoctorSpscRing ring, Function1<? super DoctorQueueSlot, Unit> read) {
        return ring.poll(read);
    }

    public static void discard(
            DoctorSpscRing ring, Function1<? super DoctorQueueSlot, Unit> read) {
        ring.discard(read);
    }

    public static <T> T withOperation(
            DoctorInputProducer producer, long operationId, long gestureToken,
            int pointerCount, boolean pressed, Function0<? extends T> block) {
        return producer.withOperation(operationId, gestureToken, pointerCount, pressed, block);
    }

    public static <T> T withOperation(
            AndroidDoctorController controller, long operationId, long gestureToken,
            int pointerCount, boolean pressed, Function0<? extends T> block) {
        return controller.withOperation(operationId, gestureToken, pointerCount, pressed, block);
    }
}
