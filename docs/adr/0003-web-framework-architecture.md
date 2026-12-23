# ADR-0003: Web framework and application boundaries

Status: Accepted

## Context

FetchStation is being rewritten as a native, in-process C++ download server. It needs browser-facing routing, JSON APIs, authentication, and authorization without coupling the transfer engines to HTTP concerns.

The v1 product is self-hosted and multi-account with a single administrator (ADR-0001). The frontend rendering strategy, detailed permission model, and persistence technology remain separate decisions.

## Decision

1. **Web framework:** Use Drogon for HTTP serving, routing, and middleware. Do not implement a custom HTTP/MVC framework.
2. **Module boundaries:** Keep HTTP controllers thin. Controllers delegate to application services, which coordinate framework-independent domain logic and native transfer engines. Drogon types must not appear in transfer-engine interfaces.
3. **API and rendering:** Build a JSON-first API. Allow server-rendered pages where useful but leave the frontend architecture, rendering mix, and redesign scope to a later decision.
4. **Authentication:** Use server-side sessions, secure cookies, and middleware-based authorization. Define account persistence, session backing storage, and detailed access rules during the data-model and implementation work.

## Consequences

- Drogon is a web adapter, not the owner of transfer state or protocol lifecycles.
- Shared application services can serve HTTP endpoints and future internal interfaces without duplicating business rules.
- Session and authorization tests must cover multi-account isolation and administrator access.
- HTTPS deployment, cookie attributes, CSRF protections, and session expiration must be specified before shipping authenticated endpoints.
- The CMake/vcpkg integration can introduce Drogon without selecting a database or frontend framework.

## Related decisions

- [ADR-0001: Protocol scope for v1](0001-protocol-scope-v1.md)
