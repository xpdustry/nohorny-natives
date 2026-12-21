// SPDX-License-Identifier: MIT
package com.xpdustry.nohorny.natives;

import java.awt.image.BufferedImage;
import java.io.IOException;
import java.nio.file.Path;
import java.util.Objects;
import javax.imageio.ImageIO;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

final class NativeClassifierTest {

    // Downloaded by Gradle via the Hugging Face Ivy repository
    private static final Path MODEL = Path.of(Objects.requireNonNull(System.getProperty("nohorny.test.vit-model")));

    @Test
    void classifySampleImage() throws IOException {
        final var image = loadSampleImage();

        try (final var classifier = NativeClassifier.create(MODEL)) {
            final var scores = classifier.classify(image);
            assertEquals(2, scores.length);
            assertEquals(1.0f, scores[0] + scores[1], 1e-5f);
            // Public model output order is [normal, nsfw]
            assertTrue(scores[0] > 0.9f, "Expected safe sample image to score normal > 0.9, got " + scores[0]);
            assertTrue(scores[1] < 0.1f, "Expected safe sample image to score nsfw < 0.1, got " + scores[1]);
        }
    }

    @Test
    void createWithMissingModel() {
        assertThrows(NativeException.class, () -> NativeClassifier.create(Path.of("missing.onnx")));
    }

    @Test
    void classifyAfterClose() throws IOException {
        final var image = loadSampleImage();

        final var classifier = NativeClassifier.create(MODEL);
        classifier.close();
        classifier.close();
        assertThrows(IllegalStateException.class, () -> classifier.classify(image));
    }

    private static BufferedImage loadSampleImage() throws IOException {
        try (final var stream = NativeClassifierTest.class.getResourceAsStream("sample.png")) {
            assertNotNull(stream);
            final var image = ImageIO.read(stream);
            assertNotNull(image);
            return image;
        }
    }
}
