let socket = null;

function initializeWebSocket() {
    // Connect to your Node.js server via WebSocket
    socket = new WebSocket('ws://localhost:3000'); // or 'ws://your-ngrok-url'
    
    socket.onopen = () => {
        console.log('✅ WebSocket connected to server');
    };
    
    socket.onmessage = (event) => {
        try {
            const gpsData = JSON.parse(event.data);
            console.log('📍 Received GPS data:', gpsData);
            processIncomingGPSData(gpsData); // Process the GPS data
        } catch (e) {
            console.error('❌ Error parsing GPS data:', e);
        }
    };
    
    socket.onerror = (error) => {
        console.error('❌ WebSocket error:', error);
    };
    
    socket.onclose = () => {
        console.log('⚠️ WebSocket disconnected. Retrying in 5 seconds...');
        setTimeout(initializeWebSocket, 5000); // Auto-reconnect
    };
}

// Initialize WebSocket when page loads
window.addEventListener('load', () => {
    initializeWebSocket();
});

// Initialize Leaflet map
const map = L.map('map').setView([12.95, 77.60], 12);

// Load OpenStreetMap tiles
L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', {
  attribution: '&copy; OpenStreetMap contributors'
}).addTo(map);

// Map small helper: map a severity string to a marker color
function severityToColor(sev) {
    if (!sev) return '#3388ff';
    if (sev.toLowerCase() === 'critical') return '#ff0000';
    if (sev.toLowerCase() === 'moderate') return '#ff8800';
    return '#ffff00';
}

// Function to create fall detect marker
function createColoredMarker(lat, lng, color, info, severity = "Low") {
    console.log('Creating marker with severity:', severity); // Debug log
    
    // Common danger icon SVG with different sizes based on severity
    const iconSizes = {
        "Critical": 28,
        "Moderate": 24,
        "Low": 20
    };
    
    const size = iconSizes[severity] || iconSizes.Low;
    
    // Define different icon styles based on severity
    const iconTypes = {
        "Critical": {
            html: `
                <div class="accident-marker critical-accident">
                    <div class="severity-dot" style="background:${color}"></div>
                    <div class="accident-icon">
                        <svg viewBox="0 0 24 24" width="${size}" height="${size}">
                            <path fill="currentColor" d="M12 5.99L19.53 19H4.47L12 5.99M12 2L1 21h22L12 2zm1 14h-2v2h2v-2zm0-6h-2v4h2v-4z"/>
                        </svg>
                    </div>
                </div>`,
            size: [size + 8, size + 16],
            anchor: [size/2 + 4, size + 8]
        },
        "Moderate": {
            html: `
                <div class="accident-marker moderate-accident">
                    <div class="severity-dot" style="background:${color}"></div>
                    <div class="accident-icon">
                        <svg viewBox="0 0 24 24" width="${size}" height="${size}">
                            <path fill="currentColor" d="M12 5.99L19.53 19H4.47L12 5.99M12 2L1 21h22L12 2zm1 14h-2v2h2v-2zm0-6h-2v4h2v-4z"/>
                        </svg>
                    </div>
                </div>`,
            size: [size + 8, size + 16],
            anchor: [size/2 + 4, size + 8]
        },
        "Low": {
            html: `
                <div class="accident-marker low-accident">
                    <div class="severity-dot" style="background:${color}"></div>
                    <div class="accident-icon">
                        <svg viewBox="0 0 24 24" width="${size}" height="${size}">
                            <path fill="currentColor" d="M12 5.99L19.53 19H4.47L12 5.99M12 2L1 21h22L12 2zm1 14h-2v2h2v-2zm0-6h-2v4h2v-4z"/>
                        </svg>
                    </div>
                </div>`,
            size: [size + 8, size + 16],
            anchor: [size/2 + 4, size + 8]
        }
    };

    const iconStyle = iconTypes[severity] || iconTypes["Low"];
    
    const icon = L.divIcon({
        className: "custom-accident-marker",
        html: iconStyle.html,
        iconSize: iconStyle.size,
        iconAnchor: iconStyle.anchor,
        popupAnchor: [0, -iconStyle.anchor[1]]
    });

    L.marker([lat, lng], { icon })
        .addTo(map)
        .bindPopup(info, {
            className: `popup-${severity.toLowerCase()}`,
            closeButton: false
        });
}

// Add initial markers
createColoredMarker(12.9716, 77.5946, "red", "severity Fall detection ");

function processIncomingGPSData(gpsData) {
    // Validate incoming data
    if (!gpsData.latitude || !gpsData.longitude) {
        console.error('❌ Invalid GPS data - missing coordinates');
        return;
    }
    
    const lat = parseFloat(gpsData.latitude);
    const lng = parseFloat(gpsData.longitude);
    const severity = gpsData.severity || 'Low';
    const speed = gpsData.speed || 'Unknown';
    const timestamp = gpsData.timestamp || new Date().toLocaleTimeString();
};