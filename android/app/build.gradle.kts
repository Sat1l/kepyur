plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// shell.nix provides the NDK and the mipsel binutils wifi-sdr needs to assemble the chip's streamer
val ndkVer: String = System.getenv("KEPYUR_NDK_VERSION") ?: "28.2.13676358"
val mipsPrefix: String = System.getenv("KEPYUR_MIPS_PREFIX") ?: "mipsel-linux-gnu-"

android {
    namespace = "com.kepyur.app"
    compileSdk = 35
    buildToolsVersion = "35.0.1"
    ndkVersion = ndkVer

    defaultConfig {
        applicationId = "com.kepyur.app"
        minSdk = 29
        targetSdk = 35
        versionCode = 2
        versionName = "0.0.2"
        ndk { abiFilters += listOf("arm64-v8a") }
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_static",
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DMIPS_AS=${mipsPrefix}as",
                    "-DMIPS_LD=${mipsPrefix}ld",
                    "-DMIPS_OBJCOPY=${mipsPrefix}objcopy",
                    "-DDEVOURER_LOG_MAX_LEVEL=INFO",
                )
                targets += listOf("kepyur")
            }
        }
    }
    externalNativeBuild {
        cmake {
            path = file("../../native/CMakeLists.txt")
            version = "3.31.6"
        }
    }
    // the release key comes from env (CI secrets, or ~/.config/kepyur/release.env); without it, the debug key
    val releaseKeystore: String? = System.getenv("KEPYUR_KEYSTORE")
    signingConfigs {
        create("release") {
            if (releaseKeystore != null) {
                storeFile = file(releaseKeystore)
                storePassword = System.getenv("KEPYUR_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("KEPYUR_KEY_ALIAS")
                keyPassword = System.getenv("KEPYUR_KEY_PASSWORD")
            }
        }
    }
    buildTypes {
        debug {
            // the DSP must run optimised even in debug builds
            externalNativeBuild { cmake { arguments += "-DCMAKE_BUILD_TYPE=Release" } }
        }
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName(if (releaseKeystore != null) "release" else "debug")
        }
    }
    // phone: the app as it is; quest: the immersive Quest build (src/quest), same application ID
    flavorDimensions += "device"
    productFlavors {
        create("phone") { dimension = "device" }
        create("quest") {
            dimension = "device"
            externalNativeBuild { cmake { arguments += "-DKEPYUR_QUEST=ON" } }
        }
    }
    buildFeatures { prefab = true }   // the OpenXR loader (quest)
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
}

dependencies {
    "questImplementation"("org.khronos.openxr:openxr_loader_for_android:1.1.63")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")  // android.jar's org.json is stubs in unit tests
}
