plugins {
    id("com.android.application")
}

android {
    namespace = "com.usm.android"
    compileSdk = 37        // Android 17 (API 37.0); needs AGP 9.1.1+ and Gradle 9.3.1+
    ndkVersion = "27.2.12479018"

    defaultConfig {
        applicationId = "com.usm.android"
        minSdk = 26            // AAudio, ANativeWindow buffers
        targetSdk = 37         // Android 17
        versionCode = 2
        versionName = "1.1"
        ndk {
            abiFilters += "arm64-v8a"   // the recompiled code and the guest-address scheme are 64-bit only
        }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=none", "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../src/android/CMakeLists.txt")
        }
    }

    // A fixed key keeps updates installable over each other (Android refuses an update signed with a different key).
    // CI passes it through the USM_KEYSTORE* variables (see .github/workflows/android.yml and tools/make_keystore.sh);
    // without them the build falls back to the debug key, which differs from machine to machine.
    val usmKeystore = System.getenv("USM_KEYSTORE")?.let { file(it) }
    val haveKey = usmKeystore != null && usmKeystore.isFile
    signingConfigs {
        if (haveKey) create("usm") {
            storeFile = usmKeystore
            storePassword = System.getenv("USM_KEYSTORE_PASSWORD")
            keyAlias = System.getenv("USM_KEY_ALIAS")
            keyPassword = System.getenv("USM_KEY_PASSWORD")
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName(if (haveKey) "usm" else "debug")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    packaging {
        jniLibs {
            useLegacyPackaging = false
        }
    }
}
