import React, { useState, useEffect } from 'react';
import { calculateFileHash, isRomCached, updateWASMs, storeROM } from '../scripts/fileUpload.js'
import { ROM_SHA1, ROM_VERSIONS } from '../scripts/romVersion.js';
import Loading from './Loading.jsx';

const FileUpload = ({ setHasRom }) => {
    const [loading, setLoading] = useState(true);
    const [error, setError] = useState(null);

    // The ROMs it takes: the US and the Japanese 1.0 release.
    const expected = ROM_VERSIONS.map((v) => ROM_SHA1[v]);

    const handleFileChange = async (event) => {
        const romFile = event.target.files[0];
        if (romFile) {
            const romBuffer = await romFile.arrayBuffer();
            setError(null);

            // Calculate the SHA-1 hash of the file
            const hash = await calculateFileHash(romBuffer);
            if (expected.includes(hash)) {
                setLoading(true);
                await storeROM(romBuffer);
                setHasRom(true);
            } else {
                setError(`Hash mismatch: expected ${expected.join(' (US) or ')} (JP), but got ${hash}.`);
            }
        }
    };
  
    // if we already uploaded previously then skip
    useEffect(() => {
        isRomCached().then(async () => {
            await updateWASMs();
            setHasRom(true);
        }).catch(async () => {
            setLoading(false);
        })
    }, []);

    if (loading) {
        return (
            <Loading/>
        );
    }

    return (
        <>
            <main>
                <div>
                    <h1>Upload Super Mario 64, US or Japan 1.0 (.z64, 8.00MB)</h1>
                    <input type="file" accept=".z64" onChange={handleFileChange} />
                    {error && <p style={{ color: 'red' }}>{error}</p>}
                    <p>Expected Hash (SHA-1): {ROM_SHA1.us} (US) or {ROM_SHA1.jp} (JP)</p>
                </div>
            </main>
        </>
    );
};

export default FileUpload;
