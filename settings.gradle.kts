@file:Suppress("UnstableApiUsage")

dependencyResolutionManagement {
    repositoriesMode = RepositoriesMode.FAIL_ON_PROJECT_REPOS
    repositories {
        mavenCentral()
        // Lets Gradle download and cache the ViT test model like any other dependency
        exclusiveContent {
            forRepository {
                ivy("https://huggingface.co") {
                    name = "huggingface"
                    patternLayout { artifact("[organisation]/[module]/resolve/[revision]/onnx/[artifact].[ext]") }
                    metadataSources { artifact() }
                }
            }
            filter {
                includeGroup("onnx-community")
            }
        }
    }
}

rootProject.name = "nohorny-natives"

includeBuild("build-logic")
