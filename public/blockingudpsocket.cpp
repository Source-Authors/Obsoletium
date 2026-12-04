// Copyright Valve Corporation, All rights reserved.
//
//

#include "blockingudpsocket.h"

#if defined(_WIN32)
#include <winsock.h>
#elif POSIX
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#define closesocket close
#endif

#include "tier0/vcrmode.h"

struct CBlockingUDPSocket::Impl
{
	sockaddr_in	m_SocketIP;
	fd_set		m_FDSet;
};

CBlockingUDPSocket::CBlockingUDPSocket() :
	m_pImpl( new Impl ),
	m_cserIP(),
	m_Socket( kInvalidSocketHandle )
{
	CreateSocket();
}

CBlockingUDPSocket::~CBlockingUDPSocket()
{
	delete m_pImpl;

	if ( m_Socket != kInvalidSocketHandle )
	{
		closesocket( m_Socket );
	}
}

bool CBlockingUDPSocket::CreateSocket()
{
	m_Socket = ::socket( PF_INET, SOCK_DGRAM, IPPROTO_UDP );
	if ( m_Socket == kInvalidSocketHandle )
	{
		return false;
	}

	sockaddr_in address = m_pImpl->m_SocketIP;
	if ( SOCKET_ERROR == ::bind( m_Socket, reinterpret_cast<sockaddr * >(&address), sizeof( address ) ) )
	{
		return false;
	}

#ifdef _WIN32
	if ( m_pImpl->m_SocketIP.sin_addr.S_un.S_addr == INADDR_ANY )
	{
		m_pImpl->m_SocketIP.sin_addr.S_un.S_addr = 0L;
	}		
#elif POSIX
	if ( m_pImpl->m_SocketIP.sin_addr.s_addr == INADDR_ANY )
	{
		m_pImpl->m_SocketIP.sin_addr.s_addr = 0L;
	}
#else
#error Please specify your platform for sockets.
#endif

	return true;
}

bool CBlockingUDPSocket::WaitForMessage( float timeOutInSeconds )
{
	FD_ZERO( &m_pImpl->m_FDSet );
	FD_SET( m_Socket, &m_pImpl->m_FDSet );//lint !e717

	const int wholeTimeOutInSeconds = (int)timeOutInSeconds;
	const float remainder = timeOutInSeconds - wholeTimeOutInSeconds;

	timeval tv = {};
	tv.tv_sec = wholeTimeOutInSeconds;
	tv.tv_usec = (int)( remainder * 1000000 + 0.5f );  // micro seconds

#ifdef _WIN32
	int nfds = 0; // Winsock ignores nfds
#else
	int nfds = static_cast< int >( hSocket ) + 1; // POSIX: highest fd + 1
#endif

	if ( SOCKET_ERROR == ::select( nfds, &m_pImpl->m_FDSet, NULL, NULL, &tv ) )
	{
		return false;
	}

	if ( FD_ISSET( m_Socket, &m_pImpl->m_FDSet) )
	{
		return true;
	}

	// Timed out
	return false;
}

unsigned int CBlockingUDPSocket::ReceiveSocketMessage( sockaddr_in *packet_from, unsigned char *buf, size_t bufsize ) const
{
	BitwiseClear( *packet_from );

	sockaddr fromaddress;
	int	fromlen = sizeof( fromaddress );

	const auto packet_length = VCRHook_recvfrom
		(
		m_Socket, 
		(char *)buf, 
		(int)bufsize, 
		0, 
		&fromaddress, 
		&fromlen 
		);

	if ( SOCKET_ERROR == packet_length )
	{
		return 0;
	}

	// In case it's parsed as a string
	buf[ packet_length ] = 0;

	// Copy over the receive address
	*packet_from = *( sockaddr_in * )&fromaddress;

	return ( unsigned int )packet_length;
}

bool CBlockingUDPSocket::SendSocketMessage( const sockaddr_in & rRecipient, const unsigned char *buf, size_t bufsize ) const
{
	// Send data
	const auto bytesSent = sendto
	(
		m_Socket, 
		(const char *)buf, 
		(int)bufsize, 
		0, 
		reinterpret_cast< const sockaddr * >( &rRecipient ), 
		sizeof( rRecipient ) 
	);

	return SOCKET_ERROR != bytesSent;
}
