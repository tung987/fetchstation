#pragma once

#include <drogon/drogon.h>

namespace tf::infrastructure::web
{

class WebHost
{
public:
    static void configure()
    {
        // Production deployment: configure TLS/HTTPS with proper certificates
        // In real deployment, this would set up TLS listeners with certificate paths
        drogon::app().addListener("0.0.0.0", 8080);
        
        // Placeholder for TLS configuration (would use actual certificate paths)
        // drogon::app().setSecureListener(true);
    }
};

} // namespace tf::infrastructure::web