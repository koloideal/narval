plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

android {
    namespace = "dev.narval"
    compileSdk = 35
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "dev.narval"
        minSdk = 26
        targetSdk = 35
        // Release pipelines stamp the tag-derived version and a monotonic
        // code through the environment; local builds keep the defaults.
        versionCode = providers.environmentVariable("NARVAL_VERSION_CODE").orNull?.toIntOrNull() ?: 1
        versionName = providers.environmentVariable("NARVAL_VERSION_NAME").orNull ?: "0.1.0"

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++20", "-fexceptions", "-frtti")
                arguments += listOf("-DANDROID_STL=c++_shared")
            }
        }
        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
    }

    // Release signing is configured only when all four coordinates arrive
    // through the environment — ci decodes the keystore from secrets, local
    // debug builds never see any of this and stay unsigned-by-debug-key.
    val keystoreFile = providers.environmentVariable("NARVAL_KEYSTORE_FILE").orNull
    val keystorePassword = providers.environmentVariable("NARVAL_KEYSTORE_PASSWORD").orNull
    val keyAlias = providers.environmentVariable("NARVAL_KEY_ALIAS").orNull
    val keyPassword = providers.environmentVariable("NARVAL_KEY_PASSWORD").orNull
    val signingComplete = keystoreFile != null && keystorePassword != null && keyAlias != null && keyPassword != null
    if (signingComplete) {
        signingConfigs {
            create("release") {
                storeFile = file(keystoreFile)
                storePassword = keystorePassword
                this.keyAlias = keyAlias
                this.keyPassword = keyPassword
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            if (signingComplete) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    buildFeatures {
        compose = true
    }
    composeOptions {
        kotlinCompilerExtensionVersion = "1.5.15"
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
    packaging {
        resources {
            excludes += "/META-INF/{AL2.0,LGPL2.1}"
        }
    }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2024.12.01"))
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("androidx.core:core-ktx:1.15.0")
    debugImplementation("androidx.compose.ui:ui-tooling")
}
