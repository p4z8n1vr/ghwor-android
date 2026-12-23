plugins { id("com.android.application") }

val sdk = rootProject.projectDir.parentFile.resolve("thirdparty/rexglue-sdk")
val ghworRecomp = providers.gradleProperty("ghworRecomp").orElse("false").get().toBooleanStrict()
val runtimeNames = listOf(
    "libSDL3.so", "librexbase.so", "librexppc.so", "librexfilesystem.so",
    "librexkernel.so", "librexxam.so", "librexxbdm.so", "librexapp.so",
    "librexapu.so", "librexapu-sdl3.so", "librexhid.so", "librexhid-sdl3.so",
    "librexui.so", "librexui-sdl3.so", "librexgpu.so", "librexgpu-xenos-vulkan.so"
)
val runtimeJni = layout.buildDirectory.dir("runtime-jni")
val stageRuntime = tasks.register<Sync>("stageRuntime") {
    from(sdk.resolve("out/android-arm64")) { include(runtimeNames) }
    into(runtimeJni.map { it.dir("arm64-v8a") })
    doFirst {
        runtimeNames.forEach { name ->
            check(sdk.resolve("out/android-arm64/$name").isFile) { "Missing runtime: $name" }
        }
    }
}

android {
    namespace = "com.p4z8n1vr.ghwor"
    compileSdk { version = release(37) { minorApiLevel = 2 } }
    ndkVersion = "30.0.16248370"
    defaultConfig {
        applicationId = "com.p4z8n1vr.ghwor"
        minSdk = 33
        targetSdk = 37
        versionCode = 1
        versionName = "0.1.0-dev"
        manifestPlaceholders["appLabel"] = if (ghworRecomp) "GHWoR" else "GHWoR Android Runtime Test"
        ndk { abiFilters += "arm64-v8a" }
        externalNativeBuild {
            cmake {
                arguments += "-DANDROID_STL=c++_shared"
                arguments += "-DGHWOR_RECOMP=$ghworRecomp"
            }
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "4.1.2"
        }
    }
    // SDLActivity opens libmain via nativeLibraryDir. Extract native libraries.
    packaging { jniLibs { useLegacyPackaging = true } }
    sourceSets.getByName("main") {
        java.srcDir(sdk.resolve("thirdparty/sdl3/android-project/app/src/main/java"))
        jniLibs.srcDir(runtimeJni.get().asFile)
    }
    if (!ghworRecomp) {
        // Only the standalone diagnostic APK needs the legacy storage permission.
        buildTypes.forEach {
            sourceSets.getByName(it.name).manifest.srcFile("src/runtimeTest/AndroidManifest.xml")
        }
    }
}
kotlin { compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17) } }
tasks.named("preBuild").configure { dependsOn(stageRuntime) }
