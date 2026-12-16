plugins {
    id("com.android.application")
}

android {
    namespace = "com.usm.langpacker"
    compileSdk = 37

    defaultConfig {
        applicationId = "com.usm.langpacker"
        minSdk = 26
        targetSdk = 37
        versionCode = 1
        versionName = "1.0"
    }

    // Same signing key as USMDroid (CI passes it through the USM_KEYSTORE* variables); debug key without them.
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
}
