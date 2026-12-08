# Reviewed transformations for pinned JUCE f8f8864. Full normalized hashes guard
# the complete source; no JUCE implementation snapshot is bundled here.
set(asio_relative_source "modules/juce_audio_devices/native/juce_ASIO_windows.cpp")
set(asio_original_sha256 "673d25a19965ef8c74c5f39a3bbad903345fb2449966f18e1a34f751895c8457")
set(asio_previous_sha256 "d37366c6ef334cff30f36857094331994535b9c7a4d784cea76ba8f3b0755234")
set(asio_patched_sha256 "2c298f4ed011f12f46d3d75b251ac3fd6bc59fb066511bf12e1a2aa86f43513b")
set(asio_old_rate [=[        if (newRates.isEmpty())
        {
            auto cr = getSampleRate();
            JUCE_ASIO_LOG ("No sample rates supported - current rate: " + String ((int) cr));

            if (cr > 0)
                newRates.add ((int) cr);
        }]=])
set(asio_new_rate [=[        // A driver may omit its running rate from canSampleRate(). Preserve the
        // validated current format instead of silently switching to another one.
        double currentRate = 0;
        if (asioObject != nullptr
            && asioObject->getSampleRate (&currentRate) == ASE_OK
            && std::isfinite (currentRate)
            && currentRate >= 1.0 && currentRate <= 192001.0)
            newRates.addIfNotAlreadyThere (currentRate);

        if (newRates.isEmpty())
            JUCE_ASIO_LOG ("No sample rates supported");]=])
set(asio_old_error "        stopTimer();\n        return errorText;")
set(asio_new_error "        stopTimer();\n        error = errorText;\n        return errorText;")
set(asio_old_prime "            updateSampleRates();\n            readLatencies();                          // doing these steps because cubase does so at this stage")
set(asio_new_prime [=[            updateSampleRates();
            // Realtek can stall after the unused dummy duplex start/stop.
            // Query names in the initialized state; open() starts the real route.
            if (getName().containsIgnoreCase ("realtek"))
            {
                reloadChannelNames();
                return {};
            }
            readLatencies();                          // doing these steps because cubase does so at this stage]=])
